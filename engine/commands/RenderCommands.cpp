#include "RenderCommands.h"

#include "StretchSupport.h"

#include "vibe/analysis/AudioExport.h"
#include "vibe/analysis/OfflineRender.h"
#include "vibe/analysis/RenderCopy.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/Clips.h"
#include "vibe/model/ProjectFile.h"
#include "vibe/model/Tracks.h"
#include "vibe/model/Transport.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace vibe::commands
{
namespace
{
namespace sc = vibe::schema::commands;

/** peakDb reported for digital silence (and the floor for anything quieter). */
constexpr double silencePeakDb = -200.0;

#if JUCE_WINDOWS
constexpr const char* absolutePathHint = "(X:\\... or \\\\server\\share\\...; '~' is not expanded)";
#else
constexpr const char* absolutePathHint = "(starting with /; '~' is not expanded)";
#endif

CommandFailure invalidParam (const std::string& path, const std::string& reason)
{
    return CommandFailure (ErrorCode::invalidParams, path + ": " + reason, nlohmann::json{{"path", path}});
}

CommandFailure ioFailure (const std::string& message, const juce::File& file)
{
    return CommandFailure (ErrorCode::ioError, message, nlohmann::json{{"path", file.getFullPathName().toStdString()}});
}

/** Validates the destination: absolute, ends in `extension` (".wav"), not a folder, and its folder exists. Checks
    only; nothing is created. */
juce::File destinationFromParam (const std::string& path, const juce::String& extension = ".wav")
{
    if (path.empty())
        throw invalidParam ("params.path", "is empty");
    if (path.find ('\0') != std::string::npos)
        throw invalidParam ("params.path", "contains a NUL character");
    // absolutePathProblem() words its message for project folders, so only its verdict is used here.
    if (model::absolutePathProblem (path))
        throw invalidParam ("params.path",
                            std::string ("must be an absolute file path ") + absolutePathHint + ": " + path);

    const juce::File file (juce::String::fromUTF8 (path.data(), static_cast<int> (path.size())));
    const auto fileName = file.getFileName();
    if (!fileName.endsWithIgnoreCase (extension) || fileName.length() <= extension.length())
        throw invalidParam ("params.path", "must name a file ending in " + extension.toStdString() +
                                               ", e.g. /path/to/mix" + extension.toStdString() + ": " + path);

    if (file.isDirectory())
        throw invalidParam ("params.path", "is an existing folder, not a file: " + path);

    const auto folder = file.getParentDirectory();
    if (!folder.isDirectory())
        throw ioFailure ("The folder of the render path does not exist: " + folder.getFullPathName().toStdString(),
                         folder);

    return file;
}

double checkedBeats (tracktion::Edit& edit, double beats, const std::string& path)
{
    if (!std::isfinite (beats))
        throw invalidParam (path, "must be a finite number");
    if (model::beatsToTime (edit, beats) > tracktion::Edit::getMaximumEditEnd())
        throw invalidParam (path, "is beyond the end of the timeline");
    return beats;
}

/** Throws invalid_params at `path` unless the range renders to at least one sample at `sampleRate` (the render is
    round(length * sampleRate) samples long, see renderToWav). */
tracktion::TimeRange atLeastOneSample (tracktion::TimeRange range, long long sampleRate, const std::string& path,
                                       const std::string& what)
{
    if (std::llround (range.getLength().inSeconds() * static_cast<double> (sampleRate)) < 1)
        throw invalidParam (path, what + " is shorter than one sample at " + std::to_string (sampleRate) + " Hz");
    return range;
}

/** The range params shared by project.render and export.audio. */
struct RangeParams
{
    std::optional<schema::RenderRange> range;
    std::optional<double> start;
    std::optional<double> end;
};

/** The time range to render, from params.range / params.start / params.end. Always at least one sample long at
    `sampleRate`. */
tracktion::TimeRange renderRange (tracktion::Edit& edit, const RangeParams& params, long long sampleRate)
{
    const bool custom = params.start.has_value() || params.end.has_value();
    if (custom)
    {
        if (params.range)
            throw invalidParam ("params.range", "must be omitted when start/end give a custom range");
        if (!params.start)
            throw invalidParam ("params.start", "is required together with end");
        if (!params.end)
            throw invalidParam ("params.end", "is required together with start");

        const auto start = checkedBeats (edit, *params.start, "params.start");
        const auto end = checkedBeats (edit, *params.end, "params.end");
        const auto startTime = model::beatsToTime (edit, start);
        const auto endTime = model::beatsToTime (edit, end);
        if (!(end > start) || !(endTime > startTime))
            throw invalidParam ("params.end", "must be greater than start");
        return atLeastOneSample ({startTime, endTime}, sampleRate, "params.end", "the range from start to end");
    }

    if (params.range.value_or (schema::RenderRange::song) == schema::RenderRange::loop)
    {
        const auto loop = model::loopOf (edit);
        return atLeastOneSample (
            {model::beatsToTime (edit, loop.start), model::beatsToTime (edit, loop.start + loop.length)}, sampleRate,
            "params.range", "the loop range");
    }

    const auto end = model::songEnd (edit);
    if (!end || *end <= tracktion::TimePosition())
        throw invalidParam ("params.range",
                            "the song is empty (no clips), so there is nothing to render; pass start and end (beats) "
                            "for a custom range");
    return atLeastOneSample ({tracktion::TimePosition(), *end}, sampleRate, "params.range", "the song");
}

/** Longest ID3 title / artist export.audio accepts, in characters (Unicode code points). */
constexpr int maxTagCharacters = 256;

/** Checks an MP3 tag text param (title, artist): at most maxTagCharacters, no control characters. */
std::string checkedTagText (const std::optional<std::string>& value, const std::string& path)
{
    if (!value)
        return {};
    const auto text = juce::String::fromUTF8 (value->data(), static_cast<int> (value->size()));
    if (text.length() > maxTagCharacters)
        throw invalidParam (path, "is longer than " + std::to_string (maxTagCharacters) + " characters");
    for (auto p = text.getCharPointer(); !p.isEmpty();)
    {
        const auto c = p.getAndAdvance();
        if (c < 0x20 || (c >= 0x7F && c <= 0x9F))
            throw invalidParam (path, "must not contain control characters (line breaks, tabs, NUL ...)");
    }
    return *value;
}

/** Highest absolute sample value of the file in dBFS (silencePeakDb for silence). */
std::optional<double> peakDbOf (const juce::File& file, const TaskControl& control)
{
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    const std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (file));
    if (reader == nullptr)
        return std::nullopt;

    const auto channels = static_cast<int> (reader->numChannels);
    std::vector<juce::Range<float>> levels (static_cast<std::size_t> (channels));
    float peak = 0.0f;
    constexpr juce::int64 part = 1 << 20;
    for (juce::int64 start = 0; start < reader->lengthInSamples; start += part)
    {
        control.throwIfCancelled();
        reader->readMaxLevels (start, std::min (part, reader->lengthInSamples - start), levels.data(), channels);
        for (const auto& level : levels)
            peak = std::max ({peak, std::abs (level.getStart()), std::abs (level.getEnd())});
    }

    if (!(peak > 0.0f))
        return silencePeakDb;
    return std::max (silencePeakDb, 20.0 * std::log10 (static_cast<double> (peak)));
}

/** T-213: what the long part of a render uses. When the engine quits, the message thread takes the render apart after
    the job's thread has ended, and only that closes the file it writes. Windows does not delete an open file, so the
    temporary files outlive the copy. Destroyed on the message thread. */
struct RenderSession
{
    RenderSession (model::Project& project, const std::optional<std::vector<std::string>>& trackIds,
                   const std::function<void()>& betweenSteps)
        : copy (project, trackIds, betweenSteps)
    {
    }

    /** A hidden file next to `target`, so that a failure never leaves a partial file there. */
    juce::TemporaryFile& addFile (const juce::File& target)
    {
        files.push_back (std::make_unique<juce::TemporaryFile> (target, juce::TemporaryFile::useHiddenFile));
        return *files.back();
    }

    std::vector<std::unique_ptr<juce::TemporaryFile>> files; ///< deleted from disk with this
    analysis::RenderCopy copy;                               ///< destroyed before the files
};

/** The project as it is now, for the long part of a render. `failed`: how messages of an io_error begin. */
std::shared_ptr<RenderSession> copyForRender (CommandContext& context,
                                              const std::optional<std::vector<std::string>>& trackIds,
                                              const std::string& failed, const juce::File& destination)
{
    auto session = std::make_shared<RenderSession> (context.requireProject(), trackIds,
                                                    [&context] { (void)context.letOthersRun(); });
    const auto& stretched = session->copy.warpedAudio();
    failIfStretching (stretched.pending());
    if (!stretched.error().empty())
        throw ioFailure (failed + "Cannot make the audio of a warped or pitched clip: " + stretched.error(),
                         destination);
    return session;
}
} // namespace

void registerRenderCommands (CommandDispatcher& dispatcher)
{
    dispatcher.registerBackgroundHandler<sc::ProjectRender> (
        [] (CommandContext& context, const schema::ProjectRenderParams& params)
        {
            auto& project = context.requireProject();
            const auto destination = destinationFromParam (params.path);

            const auto sampleRate = params.sampleRate.value_or (48000);
            if (sampleRate != 44100 && sampleRate != 48000)
                throw invalidParam ("params.sampleRate", "must be 44100 or 48000");

            // Validated before anything is written: a range shorter than one sample would produce an empty WAV.
            const auto range = renderRange (project.edit(), {params.range, params.start, params.end}, sampleRate);

            const auto failed = "Rendering to " + destination.getFullPathName().toStdString() + " failed: ";
            const auto session = copyForRender (context, std::nullopt, failed, destination);

            return [=] (const TaskControl& control)
            {
                // Render into a hidden temporary file next to the destination, then rename it over the destination,
                // so a failed render never leaves a partial file.
                const auto& temporary = session->addFile (destination);

                RenderOptions options;
                options.sampleRate = static_cast<double> (sampleRate);
                options.bitDepth = 32;
                const auto rendered = session->copy.render (range, temporary.getFile(), options, control);
                failIfStretching (rendered.pendingStretch);
                if (!rendered.ok)
                    throw ioFailure (failed + rendered.error, destination);
                // The render has closed its file: this thread can delete now, and keeps the message thread free.
                const juce::ScopeGuard deleteFiles{[&] { session->files.clear(); }};

                const auto peakDb = peakDbOf (temporary.getFile(), control);
                if (!peakDb)
                    throw ioFailure ("The rendered file could not be read back: " +
                                         temporary.getFile().getFullPathName().toStdString(),
                                     destination);

                control.throwIfCancelled();
                if (!temporary.overwriteTargetFileWithTemporary())
                    throw ioFailure ("Cannot write " + destination.getFullPathName().toStdString(), destination);

                schema::ProjectRenderResult result;
                result.path = destination.getFullPathName().toStdString();
                result.lengthSamples = rendered.numSamples;
                result.sampleRate = sampleRate;
                result.peakDb = *peakDb;
                return result;
            };
        });

    // T-083/T-084: export.audio renders the master like project.render (32-bit float, into a hidden file next to the
    // destination), then encodeWav (trim the song's effect tail, normalize, dither, requested bit depth) or
    // encodeMp3 (same trim and normalize, LAME CBR with ID3 and LAME tags) writes a hidden file next to the
    // destination before it is renamed over the destination. T-213: from a copy of the project, on a thread of its own.
    dispatcher.registerBackgroundHandler<sc::ExportAudio> (
        [] (CommandContext& context, const schema::ExportAudioParams& params)
        {
            auto& project = context.requireProject();
            auto& edit = project.edit();

            const bool mp3 = params.format == schema::AudioExportFormat::mp3;
            const juce::String extension = mp3 ? ".mp3" : ".wav";

            // Format-specific params are refused with the other format, so a mistaken call never silently loses
            // e.g. the requested bit rate.
            const auto onlyFor = [] (bool given, const std::string& path, const char* format)
            {
                if (given)
                    throw invalidParam (path, std::string ("is only for format \"") + format + "\"; omit it");
            };
            if (mp3)
            {
                onlyFor (params.bitDepth.has_value(), "params.bitDepth", "wav");
                onlyFor (params.dither.has_value(), "params.dither", "wav");
            }
            else
            {
                onlyFor (params.bitrate.has_value(), "params.bitrate", "mp3");
                onlyFor (params.title.has_value(), "params.title", "mp3");
                onlyFor (params.artist.has_value(), "params.artist", "mp3");
            }

            const auto destination = destinationFromParam (params.path, extension);

            // 44.1 and 48 kHz are MPEG-1 rates too, so MP3 needs no resampling (LAME keeps the rate).
            const auto sampleRate = params.sampleRate.value_or (48000);
            if (sampleRate != 44100 && sampleRate != 48000)
                throw invalidParam ("params.sampleRate", "must be 44100 or 48000");

            const auto bitDepth = params.bitDepth.value_or (schema::AudioExportBitDepth::_24);
            const int bits = bitDepth == schema::AudioExportBitDepth::_16   ? 16
                             : bitDepth == schema::AudioExportBitDepth::_24 ? 24
                                                                            : 32;

            const auto bitrate = params.bitrate.value_or (320);
            if (std::find (std::begin (exportMp3Bitrates), std::end (exportMp3Bitrates), bitrate) ==
                std::end (exportMp3Bitrates))
                throw invalidParam ("params.bitrate", "must be 128, 192 or 320 (kbit/s, constant bit rate)");
            const auto title = checkedTagText (params.title, "params.title");
            const auto artist = checkedTagText (params.artist, "params.artist");

            if (params.trackIds && params.trackIds->empty())
                throw invalidParam ("params.trackIds", "must list at least one track id (omit it for the full mix)");
            for (std::size_t i = 0; params.trackIds && i < params.trackIds->size(); ++i)
                if (model::findTrack (edit, (*params.trackIds)[i]) == nullptr)
                    throw invalidParam ("params.trackIds[" + std::to_string (i) + "]",
                                        "no track has the id \"" + (*params.trackIds)[i] + "\" (see project.get)");

            const RangeParams rangeParams{params.range, params.start, params.end};
            auto range = renderRange (edit, rangeParams, sampleRate);

            WavEncodeOptions encode;
            encode.bitDepth = bits;
            encode.normalize = params.normalize.value_or (false);
            encode.dither = params.dither.value_or (false);

            // Song: render up to exportMaxTailSeconds past the last clip end; encodeWav cuts the file after the last
            // sample at or above exportTailThresholdDb. Loop and custom ranges are exported exactly.
            const bool song = !params.start && !params.end &&
                              params.range.value_or (schema::RenderRange::song) == schema::RenderRange::song;
            if (song)
            {
                encode.tailStartSample =
                    std::llround (range.getLength().inSeconds() * static_cast<double> (sampleRate));
                const auto tailEnd =
                    std::min (range.getEnd() + tracktion::TimeDuration::fromSeconds (exportMaxTailSeconds),
                              tracktion::Edit::getMaximumEditEnd());
                range = {range.getStart(), tailEnd};
            }

            // T-123: tracks and groups are rendered as analysis.analyze does.
            const bool onlyTracks = params.trackIds.has_value();
            const auto failed = "Rendering the export to " + destination.getFullPathName().toStdString() + " failed: ";
            const auto session = copyForRender (context, params.trackIds, failed, destination);
            const auto format = params.format;

            return [=] (const TaskControl& control)
            {
                // Both the float render and the export go to hidden temporary files next to the destination (so a long
                // render needs room on the destination's volume, not the system temp folder); the export is renamed
                // over the destination at the end, so a failure never leaves a partial file at `path`. The
                // render's name
                // (".<name>.render_temp<hex>.wav") never matches the export's (".<name>_temp<hex>.wav"/".mp3"). The
                // render is always a WAV.
                const auto& render = session->addFile (
                    destination.getSiblingFile (destination.getFileNameWithoutExtension() + ".render.wav"));
                const auto& temporary = session->addFile (destination);

                RenderOptions options;
                options.sampleRate = static_cast<double> (sampleRate);
                options.bitDepth = 32;
                options.useMasterPlugins = !onlyTracks;
                const auto rendered = session->copy.render (range, render.getFile(), options, control);
                failIfStretching (rendered.pendingStretch);
                if (!rendered.ok)
                    throw ioFailure (failed + rendered.error, destination);
                const juce::ScopeGuard deleteFiles{[&] { session->files.clear(); }}; // as in project.render

                const auto encoded = [&]
                {
                    if (!mp3)
                        return encodeWav (render.getFile(), temporary.getFile(), encode, &control);
                    Mp3EncodeOptions mp3Options;
                    mp3Options.bitrateKbps = static_cast<int> (bitrate);
                    mp3Options.normalize = encode.normalize;
                    mp3Options.tailStartSample = encode.tailStartSample;
                    mp3Options.title = title;
                    mp3Options.artist = artist;
                    return encodeMp3 (render.getFile(), temporary.getFile(), mp3Options, &control);
                }();
                if (!encoded.ok)
                    throw ioFailure ("Exporting to " + destination.getFullPathName().toStdString() +
                                         " failed: " + encoded.error,
                                     destination);

                control.throwIfCancelled();
                if (!temporary.overwriteTargetFileWithTemporary())
                    throw ioFailure ("Cannot write " + destination.getFullPathName().toStdString(), destination);

                schema::ExportAudioResult result;
                result.path = destination.getFullPathName().toStdString();
                result.format = format;
                result.sampleRate = sampleRate;
                if (mp3)
                    result.bitrate = bitrate;
                else
                    result.bitDepth = bitDepth;
                result.channels = encoded.numChannels;
                result.lengthSamples = encoded.numSamples;
                result.tailSeconds = static_cast<double> (encoded.tailSamples) / static_cast<double> (sampleRate);
                result.gainDb = encoded.gainDb;
                result.peakDb = encoded.peakDb;
                result.dither = encoded.dithered;
                result.nonFiniteSamples = encoded.nonFiniteSamples;
                return result;
            };
        });
}
} // namespace vibe::commands
