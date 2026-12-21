#include "RenderCommands.h"

#include "vibe/analysis/AudioExport.h"
#include "vibe/analysis/OfflineRender.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/Clips.h"
#include "vibe/model/ProjectFile.h"
#include "vibe/model/Tracks.h"
#include "vibe/model/Transport.h"

#include <algorithm>
#include <cmath>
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

/** Highest absolute sample value of the file in dBFS (silencePeakDb for silence). */
std::optional<double> peakDbOf (const juce::File& file)
{
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    const std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (file));
    if (reader == nullptr)
        return std::nullopt;

    const auto channels = static_cast<int> (reader->numChannels);
    std::vector<juce::Range<float>> levels (static_cast<std::size_t> (channels));
    reader->readMaxLevels (0, reader->lengthInSamples, levels.data(), channels);

    float peak = 0.0f;
    for (const auto& level : levels)
        peak = std::max ({peak, std::abs (level.getStart()), std::abs (level.getEnd())});

    if (!(peak > 0.0f))
        return silencePeakDb;
    return std::max (silencePeakDb, 20.0 * std::log10 (static_cast<double> (peak)));
}
} // namespace

void registerRenderCommands (CommandDispatcher& dispatcher)
{
    dispatcher.registerHandler<sc::ProjectRender> (
        [] (CommandContext& context, const schema::ProjectRenderParams& params)
        {
            auto& project = context.requireProject();
            const auto destination = destinationFromParam (params.path);

            const auto sampleRate = params.sampleRate.value_or (48000);
            if (sampleRate != 44100 && sampleRate != 48000)
                throw invalidParam ("params.sampleRate", "must be 44100 or 48000");

            // Validated before anything is written: a range shorter than one sample would produce an empty WAV.
            const auto range = renderRange (project.edit(), {params.range, params.start, params.end}, sampleRate);

            // Render into a hidden temporary file next to the destination, then rename it over the destination,
            // so a failed render never leaves a partial file (the TemporaryFile destructor deletes it).
            const juce::TemporaryFile temporary (destination, juce::TemporaryFile::useHiddenFile);

            RenderOptions options;
            options.sampleRate = static_cast<double> (sampleRate);
            options.bitDepth = 32;
            const auto rendered = renderToWav (project, range, temporary.getFile(), options);
            if (!rendered.ok)
                throw ioFailure ("Rendering to " + destination.getFullPathName().toStdString() +
                                     " failed: " + rendered.error,
                                 destination);

            const auto peakDb = peakDbOf (temporary.getFile());
            if (!peakDb)
                throw ioFailure ("The rendered file could not be read back: " +
                                     temporary.getFile().getFullPathName().toStdString(),
                                 destination);

            if (!temporary.overwriteTargetFileWithTemporary())
                throw ioFailure ("Cannot write " + destination.getFullPathName().toStdString(), destination);

            schema::ProjectRenderResult result;
            result.path = destination.getFullPathName().toStdString();
            result.lengthSamples = rendered.numSamples;
            result.sampleRate = sampleRate;
            result.peakDb = *peakDb;
            return result;
        });

    // T-083: export.audio renders the master like project.render (32-bit float, into a hidden file next to the
    // destination), then
    // encodeWav trims the song's effect tail, normalizes, dithers and writes the requested bit depth next to the
    // destination before renaming it over the destination.
    dispatcher.registerHandler<sc::ExportAudio> (
        [] (CommandContext& context, const schema::ExportAudioParams& params)
        {
            auto& project = context.requireProject();
            auto& edit = project.edit();

            // Only WAV so far; T-084 adds "mp3" (extension .mp3).
            const juce::String extension = ".wav";
            const auto destination = destinationFromParam (params.path, extension);

            const auto sampleRate = params.sampleRate.value_or (48000);
            if (sampleRate != 44100 && sampleRate != 48000)
                throw invalidParam ("params.sampleRate", "must be 44100 or 48000");

            const auto bitDepth = params.bitDepth.value_or (schema::AudioExportBitDepth::_24);
            const int bits = bitDepth == schema::AudioExportBitDepth::_16   ? 16
                             : bitDepth == schema::AudioExportBitDepth::_24 ? 24
                                                                            : 32;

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

            // Both the float render and the export go to hidden temporary files next to the destination (so a long
            // render needs room on the destination's volume, not the system temp folder); the export is renamed over
            // the destination at the end, so a failure never leaves a partial file at `path`. The TemporaryFile
            // destructors delete both on every path. The render's name (".<name>.render_temp<hex>.wav") never
            // matches the export's (".<name>_temp<hex>.wav").
            const juce::TemporaryFile render (
                destination.getSiblingFile (destination.getFileNameWithoutExtension() + ".render" + extension),
                juce::TemporaryFile::useHiddenFile);
            const juce::TemporaryFile temporary (destination, juce::TemporaryFile::useHiddenFile);

            RenderOptions options;
            options.sampleRate = static_cast<double> (sampleRate);
            options.bitDepth = 32;
            const auto rendered = renderToWav (project, range, render.getFile(), options);
            if (!rendered.ok)
                throw ioFailure ("Rendering the export to " + destination.getFullPathName().toStdString() +
                                     " failed: " + rendered.error,
                                 destination);

            const auto encoded = encodeWav (render.getFile(), temporary.getFile(), encode);
            if (!encoded.ok)
                throw ioFailure ("Exporting to " + destination.getFullPathName().toStdString() +
                                     " failed: " + encoded.error,
                                 destination);

            if (!temporary.overwriteTargetFileWithTemporary())
                throw ioFailure ("Cannot write " + destination.getFullPathName().toStdString(), destination);

            schema::ExportAudioResult result;
            result.path = destination.getFullPathName().toStdString();
            result.format = params.format;
            result.sampleRate = sampleRate;
            result.bitDepth = bitDepth;
            result.channels = encoded.numChannels;
            result.lengthSamples = encoded.numSamples;
            result.tailSeconds = static_cast<double> (encoded.tailSamples) / static_cast<double> (sampleRate);
            result.gainDb = encoded.gainDb;
            result.peakDb = encoded.peakDb;
            result.dither = encoded.dithered;
            result.nonFiniteSamples = encoded.nonFiniteSamples;
            return result;
        });
}
} // namespace vibe::commands
