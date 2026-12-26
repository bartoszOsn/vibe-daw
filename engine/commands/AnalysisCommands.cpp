#include "AnalysisCommands.h"

#include "DeviceCommandSupport.h"
#include "SampleFileSupport.h"
#include "StretchSupport.h"

#include "vibe/analysis/AnalysisDescription.h"
#include "vibe/analysis/AnalysisRender.h"
#include "vibe/analysis/Audition.h"
#include "vibe/analysis/DrumKitDescription.h"
#include "vibe/analysis/LevelStats.h"
#include "vibe/analysis/OnsetEnvelope.h"
#include "vibe/analysis/PitchDetection.h"
#include "vibe/analysis/Spectrogram.h"
#include "vibe/analysis/SpectrumStats.h"
#include "vibe/analysis/TempoDetection.h"
#include "vibe/audio/BuiltinDrumSynth.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/Clips.h"
#include "vibe/model/DeviceParameters.h"
#include "vibe/model/DevicePresets.h"
#include "vibe/model/Devices.h"
#include "vibe/model/Tracks.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <future>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace vibe::commands
{
namespace
{
namespace sc = vibe::schema::commands;

/** Sample rate of every analysis render (T-063). */
constexpr double analyzeSampleRate = 48000.0;

/** Longest range a client may analyse, in seconds of song time; longer material is analysed in parts. T-066: 5 minutes
    keeps one call well inside the MCP server's 55 s request timeout (measured in a Linux Debug build, 3 synth+reverb
    tracks, with a spectrogram: 60 s -> 6.3 s, 300 s -> 31 s, 600 s -> 68 s). */
constexpr double maxAnalyzeRangeSeconds = 5.0 * 60.0;

/** Spectrogram size limits for clients: the T-062 suggested per-side cap keeps the PNG well under 1 MB. */
constexpr int defaultSpectrogramWidth = 1024;
constexpr int defaultSpectrogramHeight = 512;
static_assert (analysis::spectrogramDefaultMaxAgentSize == 1024, "keep the SpectrogramRequest schema limits in sync");

CommandFailure invalidParam (const std::string& path, const std::string& reason)
{
    return CommandFailure (ErrorCode::invalidParams, path + ": " + reason, nlohmann::json{{"path", path}});
}

/** 10 log10(power), floored at levelFloorDb (-160) for no power. */
double powerToDb (double power)
{
    if (!(power > 0.0) || !std::isfinite (power))
        return analysis::levelFloorDb;
    return std::max (analysis::levelFloorDb, 10.0 * std::log10 (power));
}

struct Target
{
    analysis::AnalysisTarget render;
    std::optional<std::vector<std::string>> reportedIds;
};

Target targetFromParams (tracktion::Edit& edit, const schema::AnalysisAnalyzeParams& params)
{
    const auto kind = params.target.value_or (schema::AnalysisTargetKind::master);
    if (kind == schema::AnalysisTargetKind::master)
    {
        if (params.trackIds)
            throw invalidParam ("params.trackIds", "is only allowed with target \"tracks\"");
        return {analysis::AnalysisTarget::master(), std::nullopt};
    }

    if (!params.trackIds)
        throw invalidParam ("params.trackIds", "is required with target \"tracks\" (track ids from project.get)");
    if (params.trackIds->empty())
        throw invalidParam ("params.trackIds", "must list at least one track id");

    std::vector<std::string> ids;
    std::set<std::string> seen;
    for (std::size_t i = 0; i < params.trackIds->size(); ++i)
    {
        const auto& id = (*params.trackIds)[i];
        const auto path = "params.trackIds[" + std::to_string (i) + "]";
        if (model::findTrack (edit, id) == nullptr)
            throw invalidParam (path, "no track has the id \"" + id + "\" (see project.get)");
        if (seen.insert (id).second)
            ids.push_back (id);
    }
    return {analysis::AnalysisTarget::tracks (ids), ids};
}

struct BeatRange
{
    double start = 0.0;
    double end = 0.0;
};

/** The beat range to analyse: params.start/end, or the whole song. Throws invalid_params for an empty, reversed,
    too short (under one sample) or too long range. */
BeatRange rangeFromParams (tracktion::Edit& edit, const schema::AnalysisAnalyzeParams& params)
{
    const auto seconds = [&edit] (double beats) { return model::beatsToTime (edit, beats).inSeconds(); };
    const auto maxSeconds = tracktion::Edit::getMaximumEditEnd().inSeconds();

    BeatRange range;
    std::string path = "params.end";
    if (params.start.has_value() || params.end.has_value())
    {
        if (!params.start)
            throw invalidParam ("params.start", "is required together with end");
        if (!params.end)
            throw invalidParam ("params.end", "is required together with start");
        range = {*params.start, *params.end};
        for (const auto& [value, where] : {std::pair{range.start, "params.start"}, std::pair{range.end, "params.end"}})
        {
            if (!std::isfinite (value) || value < 0.0)
                throw invalidParam (where, "must be a finite number of beats >= 0");
            if (seconds (value) > maxSeconds)
                throw invalidParam (where, "is beyond the end of the timeline");
        }
        if (!(range.end > range.start))
            throw invalidParam ("params.end", "must be greater than start (the range is empty)");
    }
    else
    {
        const auto end = model::songEnd (edit);
        if (!end || *end <= tracktion::TimePosition())
            throw invalidParam ("params", "the song is empty (no clips), so there is nothing to analyse; pass start "
                                          "and end (beats) for a custom range");
        range = {0.0, edit.tempoSequence.toBeats (*end).inBeats()};
        path = "params";
    }

    const auto lengthSeconds = seconds (range.end) - seconds (range.start);
    if (std::llround (lengthSeconds * analyzeSampleRate) < 1)
        throw invalidParam (path, "the range is shorter than one sample");
    if (lengthSeconds > maxAnalyzeRangeSeconds)
        throw invalidParam (path, "the range is " +
                                      std::to_string (static_cast<long long> (std::ceil (lengthSeconds))) +
                                      " s long; at most 300 s (5 minutes) can be analysed at once, pass start and "
                                      "end to analyse it in parts");
    return range;
}

/** Throws the failure of an analysis render. */
void requireRendered (const analysis::AnalysisRenderResult& rendered)
{
    switch (rendered.error)
    {
    case analysis::AnalysisRenderError::none:
        return;
    case analysis::AnalysisRenderError::invalidTarget:
        throw invalidParam ("params.trackIds", rendered.message);
    case analysis::AnalysisRenderError::invalidRange:
    case analysis::AnalysisRenderError::invalidArgument:
        throw invalidParam ("params", rendered.message);
    case analysis::AnalysisRenderError::stretching:
        failIfStretching (rendered.pendingStretch);
        [[fallthrough]];
    case analysis::AnalysisRenderError::renderFailed:
        throw CommandFailure (ErrorCode::internalError, "The analysis render failed: " + rendered.message);
    }
}

/** The analysis of one render: levels, spectrum and (optionally) the spectrogram PNG. Computed on worker threads. */
struct Measurements
{
    analysis::LevelStats levels;
    analysis::SpectrumStats spectrum;
    juce::MemoryBlock png;
};

Measurements measure (const juce::AudioBuffer<float>& audio, double sampleRate, const analysis::AnalysisWindow& window,
                      const std::optional<analysis::SpectrogramOptions>& spectrogram)
{
    std::vector<const float*> range;
    for (int ch = 0; ch < audio.getNumChannels(); ++ch)
        range.push_back (audio.getReadPointer (ch) + window.offset);
    const std::span<const float* const> channels (range);

    // The three analyses are independent and only read the buffer: run them in parallel.
    auto levels = std::async (std::launch::async, [&]
                              { return analysis::measureLevels (audio, sampleRate, window.offset, window.length); });
    auto spectrum = std::async (std::launch::async,
                                [&] { return analysis::measureSpectrum (channels, window.length, sampleRate); });
    juce::MemoryBlock png;
    if (spectrogram)
        png = analysis::encodeSpectrogramPng (
            analysis::renderSpectrogram (channels, window.length, sampleRate, *spectrogram));

    return {levels.get(), spectrum.get(), std::move (png)};
}

schema::AnalysisLevels toSchema (const analysis::LevelStats& stats)
{
    schema::AnalysisLevels levels;
    levels.integratedLufs = stats.integratedLufs;
    levels.maxShortTermLufs = stats.maxShortTermLufs;
    levels.maxMomentaryLufs = stats.maxMomentaryLufs;
    levels.loudnessRangeLu = stats.loudnessRangeLu;
    levels.samplePeakDb = stats.samplePeakDb;
    levels.truePeakDb = stats.truePeakDb;
    levels.crestFactorDb = stats.crestFactorDb;
    levels.clippedSamples = stats.clippedSamples;
    levels.correlation = stats.correlation;
    for (const auto& channel : stats.channels)
        levels.channels.push_back ({channel.samplePeakDb, channel.truePeakDb, channel.rmsDb});
    return levels;
}

schema::AnalysisSpectrum toSchema (const analysis::SpectrumStats& stats)
{
    schema::AnalysisSpectrum spectrum;
    for (const auto& band : stats.bands)
    {
        schema::AnalysisBand out;
        out.name = nlohmann::json (std::string (band.name)).get<schema::AnalysisBandName>();
        out.lowHz = band.lowHz;
        out.highHz = band.highHz;
        out.powerDb = powerToDb (band.power);
        out.relativeDb = band.relativeDb;
        spectrum.bands.push_back (out);
    }
    spectrum.totalPowerDb = powerToDb (stats.totalPower);
    spectrum.centroidHz = stats.centroidHz;
    spectrum.rolloffHz = stats.rolloffHz;
    return spectrum;
}

/** invalid_params unless the caller's phrase (analysis.audition) has 1..auditionMaxPhraseNotes notes, each longer than
    0 beats and ending by auditionMaxPhraseBeats. */
void validatePhrase (const std::vector<schema::NoteInput>& notes)
{
    if (notes.empty())
        throw invalidParam ("params.phrase", "must contain at least one note (omit it for the reference phrase)");
    if (notes.size() > analysis::auditionMaxPhraseNotes)
        throw invalidParam ("params.phrase", "has " + std::to_string (notes.size()) + " notes; at most " +
                                                 std::to_string (analysis::auditionMaxPhraseNotes) + " are allowed");
    for (std::size_t i = 0; i < notes.size(); ++i)
    {
        const auto path = "params.phrase[" + std::to_string (i) + "]";
        const auto& note = notes[i];
        if (!std::isfinite (note.start) || !std::isfinite (note.length) || !(note.length > 0.0))
            throw invalidParam (path + ".length", "must be a finite number of beats > 0");
        if (note.start + note.length > analysis::auditionMaxPhraseBeats)
            throw invalidParam (path, "ends at beat " + juce::String (note.start + note.length).toStdString() +
                                          "; every note must end by beat 64 (32 s at 120 BPM)");
    }
}

/** Spectrogram options for a request (sizes are range-checked by the schema when the params are parsed). */
analysis::SpectrogramOptions spectrogramOptions (const schema::SpectrogramRequest& request, double startSeconds)
{
    analysis::SpectrogramOptions options;
    options.width = static_cast<int> (request.width.value_or (defaultSpectrogramWidth));
    options.height = static_cast<int> (request.height.value_or (defaultSpectrogramHeight));
    options.startSeconds = startSeconds;
    return options;
}

/** Writes the PNG into the analysis output folder and describes it for the result (io_error if it cannot be
    written). */
schema::AnalysisSpectrogram writeSpectrogram (analysis::AnalysisOutputs& outputs, const juce::MemoryBlock& png,
                                              const analysis::SpectrogramOptions& options,
                                              const schema::SpectrogramRequest& request)
{
    const auto file = outputs.write (png, "spectrogram", "png");
    if (file == juce::File{})
        throw CommandFailure (ErrorCode::ioError,
                              "Cannot write the spectrogram into " + outputs.folder().getFullPathName().toStdString(),
                              nlohmann::json{{"path", outputs.folder().getFullPathName().toStdString()}});
    schema::AnalysisSpectrogram image;
    image.path = file.getFullPathName().toStdString();
    image.width = options.width;
    image.height = options.height;
    image.byteSize = static_cast<std::int64_t> (png.getSize());
    if (request.base64.value_or (false))
        image.base64 = juce::Base64::toBase64 (png.getData(), png.getSize()).toStdString();
    return image;
}

/** The audition's analysis of `audio` (whole buffer). */
struct AuditionMeasurements
{
    Measurements output;
    std::optional<Measurements> reference;
    std::string drums; ///< describeDrumKit(), for the drum synth only
};

/** T-149: the audio of a file as a clip in a project would play it, with some context around the range. */
struct FileAudio
{
    juce::AudioBuffer<float> audio;
    analysis::AnalysisWindow window;
    schema::AnalysedFile file;
    double startSeconds = 0.0;
    double endSeconds = 0.0;
};

FileAudio readFileAudio (const samples::FileRequest& request, const schema::AnalysisAnalyzeFileParams& params,
                         const TaskControl& control)
{
    auto opened = samples::openAudioFile (request);
    if (const auto* failure = std::get_if<samples::ReadFailure> (&opened))
        failToRead (*failure, request.file);
    auto source = std::move (std::get<std::unique_ptr<juce::AudioFormatReader>> (opened));

    FileAudio result;
    result.file.lengthSeconds = static_cast<double> (source->lengthInSamples) / source->sampleRate;
    result.file.sampleRate = source->sampleRate;
    result.file.channels = static_cast<std::int64_t> (source->numChannels);
    result.startSeconds = params.startSeconds.value_or (0.0);
    result.endSeconds = std::min (params.endSeconds.value_or (result.file.lengthSeconds), result.file.lengthSeconds);
    if (result.startSeconds >= result.file.lengthSeconds)
        throw invalidParam ("params.startSeconds", "is not before the end of the file (" +
                                                       juce::String (result.file.lengthSeconds, 3).toStdString() +
                                                       " s)");
    if (params.endSeconds && *params.endSeconds <= result.startSeconds)
        throw invalidParam ("params.endSeconds", "must be greater than startSeconds (the range is empty)");
    const auto seconds = result.endSeconds - result.startSeconds;
    if (seconds > maxAnalyzeRangeSeconds)
        throw invalidParam ("params.endSeconds", "the range is " + std::to_string (std::llround (std::ceil (seconds))) +
                                                     " s long; at most 300 s (5 minutes) can be analysed at once, pass "
                                                     "startSeconds and endSeconds to analyse the file in parts");
    const auto length = static_cast<int> (std::max (1LL, std::llround (seconds * analyzeSampleRate)));
    // The same context as analysis.analyze renders for a clip at the start of the song: for the true peak at the edges,
    // and because the blocks in which a clip is resampled are counted from there.
    const auto contextStart = std::max (0.0, result.startSeconds - analysis::analysisContextBeforeSeconds);
    const auto before = static_cast<int> (std::llround ((result.startSeconds - contextStart) * analyzeSampleRate));
    const auto after = static_cast<int> (analysis::analysisContextAfterSeconds * analyzeSampleRate);
    result.window = {0.0, 0.0, before, length};
    result.audio.setSize (2, before + length + after);
    result.audio.clear();

    samples::StereoReader reader (std::move (source), analyzeSampleRate, samples::StereoReader::Resampling::asClip,
                                  contextStart);
    constexpr int block = 65536;
    for (int position = 0; position < result.audio.getNumSamples(); position += block)
    {
        control.throwIfCancelled();
        const auto count = std::min (block, result.audio.getNumSamples() - position);
        if (reader.read (result.audio.getWritePointer (0, position), result.audio.getWritePointer (1, position),
                         count) < count)
            break;
    }
    if (reader.failed())
        failToRead ({samples::ReadFailure::Kind::ioError,
                     "Cannot read the audio file: " + request.file.getFullPathName().toStdString()},
                    request.file);
    return result;
}

/** T-149: tempo, pitch and key of the range, as far as they can be told, and a sentence about them. */
void describeMusic (const FileAudio& input, schema::AnalysisAnalyzeFileResult& result, const TaskControl& control)
{
    const float* const channels[] = {input.audio.getReadPointer (0, static_cast<int> (input.window.offset)),
                                     input.audio.getReadPointer (1, static_cast<int> (input.window.offset))};
    const auto number = [] (double value, int decimals) { return juce::String (value, decimals).toStdString(); };
    const auto rounded = [] (double value, double steps) { return std::round (value * steps) / steps + 0.0; };
    const auto percent = [] (double value) { return std::round (value * 100.0) / 100.0; };
    const auto signedCents = [] (double cents)
    { return std::string (cents < 0.0 ? "" : "+") + std::to_string (std::lround (cents)) + " cents"; };

    analysis::OnsetAnalyser onsets (analyzeSampleRate, 2);
    onsets.process (channels, static_cast<int> (input.window.length));
    control.throwIfCancelled();
    if (const auto tempo = analysis::detectTempo (onsets.finish());
        tempo.bpm > 0.0 && tempo.confidence >= analysis::reliableConfidence)
    {
        schema::FileTempo found;
        // A whole number if that moves no beat by more than 10 ms, as in analysis.detectTempo.
        const auto whole = std::round (tempo.bpm);
        found.bpm = tempo.fits (whole, 0.01) ? whole : rounded (tempo.bpm, 1000.0);
        found.confidence = percent (tempo.confidence);
        result.description += " Tempo: about " + number (found.bpm, 1) + " BPM";
        for (const auto& alternative : tempo.alternatives)
        {
            found.alternatives.push_back (rounded (alternative.bpm * found.bpm / tempo.bpm, 1000.0));
            result.description +=
                (found.alternatives.size() == 1 ? ", or " : " or ") + number (found.alternatives.back(), 1);
        }
        result.description += ".";
        result.tempo = std::move (found);
    }

    control.throwIfCancelled();
    const auto music = analysis::analysePitch (channels, input.window.length, analyzeSampleRate);
    if (music.pitch)
    {
        const auto& pitch = *music.pitch;
        result.pitch =
            schema::FilePitch{analysis::noteName (pitch.midiNote), pitch.midiNote, rounded (pitch.cents, 10.0),
                              rounded (pitch.frequencyHz, 100.0), percent (pitch.confidence)};
        result.description += " Pitch: " + result.pitch->note + " (" + number (pitch.frequencyHz, 1) + " Hz, " +
                              signedCents (pitch.cents) + ").";
    }
    if (music.key)
    {
        const auto& key = *music.key;
        result.key = schema::FileKey{analysis::keyName (key.key), percent (key.confidence),
                                     analysis::keyName (key.alternative), rounded (key.tuningCents, 1.0)};
        result.description += " Key: " + result.key->name +
                              (key.confidence < 0.5 ? " or " + result.key->alternative : std::string()) + ", tuning " +
                              signedCents (key.tuningCents) + " from A = 440 Hz.";
    }
}

/** What the long part of an audition uses. Destroyed on the message thread. */
struct AuditionSession
{
    AuditionSession (tracktion::Engine& engine, schema::TrackKind kind, const juce::File& scratchFolder)
        : audition (engine, kind, scratchFolder)
    {
    }

    analysis::AuditionEdit audition;
    tracktion::Plugin::Ptr plugin;
    juce::AudioBuffer<float> reference; ///< effects only: what the plugin gets
};
} // namespace

void registerAnalysisCommands (CommandDispatcher& dispatcher)
{
    dispatcher.registerBackgroundHandler<sc::AnalysisAnalyze> (
        [] (CommandContext& context, const schema::AnalysisAnalyzeParams& params)
        {
            auto& project = context.requireProject();
            auto& edit = project.edit();

            const auto target = targetFromParams (edit, params);
            const auto range = rangeFromParams (edit, params);

            std::optional<analysis::SpectrogramOptions> spectrogram;
            if (params.spectrogram)
                spectrogram =
                    spectrogramOptions (*params.spectrogram, model::beatsToTime (edit, range.start).inSeconds());

            // Render the range with context around it (analysisWindow), then measure only the range itself.
            const auto window = analysis::analysisWindow (project, range.start, range.end, analyzeSampleRate);
            auto& outputs = context.analysisOutputs();
            analysis::AnalysisRenderOptions renderOptions;
            renderOptions.sampleRate = analyzeSampleRate;
            if (outputs.ensureFolder())
                renderOptions.scratchFolder = outputs.folder();
            const auto render = std::make_shared<analysis::AnalysisRender> (
                project, target.render, window.renderStartBeat, window.renderEndBeat, renderOptions,
                [&context] { (void)context.letOthersRun(); });
            if (render->problem())
                requireRendered (*render->problem());

            return [render, params, window, range, spectrogram, &outputs,
                    ids = target.reportedIds] (const TaskControl& control)
            {
                const auto rendered = render->run (control);
                requireRendered (rendered);
                if (window.offset + window.length > rendered.audio.getNumSamples() || window.length < 1)
                    throw CommandFailure (ErrorCode::internalError, "The analysis render is shorter than the range");

                const auto measured = measure (rendered.audio, rendered.sampleRate, window, spectrogram);

                schema::AnalysisAnalyzeResult result;
                result.target = params.target.value_or (schema::AnalysisTargetKind::master);
                result.trackIds = ids;
                result.start = range.start;
                result.end = range.end;
                result.durationSeconds = static_cast<double> (window.length) / rendered.sampleRate;
                result.sampleRate = std::llround (rendered.sampleRate);
                result.levels = toSchema (measured.levels);
                result.spectrum = toSchema (measured.spectrum);
                result.description = analysis::describeAnalysis (measured.levels, measured.spectrum);

                if (spectrogram)
                    control.onMessageThread (
                        [&] {
                            result.spectrogram =
                                writeSpectrogram (outputs, measured.png, *spectrogram, *params.spectrogram);
                        });
                return result;
            };
        });

    dispatcher.registerBackgroundHandler<sc::AnalysisAnalyzeFile> (
        [] (CommandContext& context, const schema::AnalysisAnalyzeFileParams& params)
        {
            const auto request = requireReadableFile (context, params.filePath);
            auto& outputs = context.analysisOutputs();
            return [request, params, &outputs] (const TaskControl& control)
            {
                const auto input = readFileAudio (request, params, control);
                std::optional<analysis::SpectrogramOptions> spectrogram;
                if (params.spectrogram)
                    spectrogram = spectrogramOptions (*params.spectrogram, input.startSeconds);
                const auto measured = measure (input.audio, analyzeSampleRate, input.window, spectrogram);
                control.throwIfCancelled();

                schema::AnalysisAnalyzeFileResult result;
                result.startSeconds = input.startSeconds;
                result.endSeconds = input.endSeconds;
                result.file = input.file;
                result.levels = toSchema (measured.levels);
                result.spectrum = toSchema (measured.spectrum);
                result.description = analysis::describeAnalysis (measured.levels, measured.spectrum);
                describeMusic (input, result, control);
                if (spectrogram)
                    control.onMessageThread (
                        [&] {
                            result.spectrogram =
                                writeSpectrogram (outputs, measured.png, *spectrogram, *params.spectrogram);
                        });
                return result;
            };
        },
        ProjectRequirement::none);

    dispatcher.registerBackgroundHandler<sc::AnalysisAudition> (
        [] (CommandContext& context, const schema::AnalysisAuditionParams& params)
        {
            auto& engine = context.engine();
            const auto entry = device_support::requireAnyCataloguePlugin (engine, params.pluginId);
            const bool instrument = entry.info.category == schema::PluginCategory::instrument;
            if (params.phrase && !instrument)
                throw invalidParam ("params.phrase", "\"" + params.pluginId +
                                                         "\" is an effect: effects process the built-in reference "
                                                         "signal, only instruments play a phrase");
            if (params.phrase)
                validatePhrase (*params.phrase);
            const auto& notes = params.phrase ? *params.phrase : analysis::auditionNotesFor (entry.info.id);

            auto& outputs = context.analysisOutputs();
            if (!outputs.ensureFolder())
                throw CommandFailure (ErrorCode::ioError,
                                      "Cannot create the analysis folder " +
                                          outputs.folder().getFullPathName().toStdString(),
                                      nlohmann::json{{"path", outputs.folder().getFullPathName().toStdString()}});

            // A temporary Edit that belongs to no project (ADR-078 spirit: the project is only ever read, here not
            // even that).
            const auto session = std::make_shared<AuditionSession> (
                engine, instrument ? schema::TrackKind::midi : schema::TrackKind::audio, outputs.folder());
            auto& audition = session->audition;
            const auto plugin = device_support::createDevice (audition.edit(), entry);
            session->plugin = plugin;
            audition.addDevice (plugin);

            std::optional<schema::DevicePreset> preset;
            if (params.presetId)
            {
                preset = device_support::requirePreset (*plugin, *params.presetId, context.vst3PresetRoots(),
                                                        "params.presetId");
                if (!model::loadDevicePreset (*plugin, *preset))
                    throw invalidParam ("params.presetId", "the plugin could not load preset \"" + preset->name + "\"");
            }
            if (params.parameters)
            {
                for (std::size_t i = 0; i < params.parameters->size(); ++i)
                {
                    const auto& parameter = (*params.parameters)[i];
                    const auto path = "params.parameters[" + std::to_string (i) + "]";
                    device_support::requireParameter (*plugin, parameter.parameterId, path + ".parameterId");
                    device_support::setParameter (*plugin, parameter.parameterId, parameter.value_,
                                                  parameter.normalized, parameter.text, path);
                }
            }
            // The tree of the temporary Edit holds the hosted plugin's state as it is now (as a save flush would).
            model::storePluginStateOutsideUndo (*plugin);

            double contentSeconds = 0.0;
            auto& reference = session->reference;
            if (instrument)
            {
                audition.setPhrase (notes);
                contentSeconds = analysis::AuditionEdit::beatsToSeconds (analysis::phraseEndBeats (notes));
            }
            else
            {
                reference = analysis::auditionReferenceSignal (analysis::auditionSampleRate);
                if (!audition.setAudio (reference, analysis::auditionSampleRate))
                    throw CommandFailure (ErrorCode::ioError,
                                          "Cannot write the reference signal into " +
                                              outputs.folder().getFullPathName().toStdString(),
                                          nlohmann::json{{"path", outputs.folder().getFullPathName().toStdString()}});
                contentSeconds = analysis::auditionReferenceSignalSeconds;
            }

            analysis::AnalysisRenderOptions renderOptions;
            renderOptions.sampleRate = analysis::auditionSampleRate;
            renderOptions.scratchFolder = outputs.folder();
            std::optional<analysis::SpectrogramOptions> spectrogram;
            if (params.spectrogram)
                spectrogram = spectrogramOptions (*params.spectrogram, 0.0);
            // The drum synth's description also names every drum (T-145). Its values are read here, on the message
            // thread.
            std::optional<audio::BuiltinDrumSynthPlugin::Values> drumValues;
            if (const auto* drums = dynamic_cast<const audio::BuiltinDrumSynthPlugin*> (plugin.get()))
                drumValues = drums->setValues();
            const auto seconds = contentSeconds + analysis::auditionTailSeconds;

            return [session, params, preset, spectrogram, drumValues, renderOptions, seconds, instrument, &outputs,
                    info = entry.info, presetRoots = context.vst3PresetRoots()] (const TaskControl& control)
            {
                const auto rendered = session->audition.render (seconds, renderOptions, control);
                if (!rendered.ok())
                    throw CommandFailure (ErrorCode::internalError, "The audition render failed: " + rendered.message);

                const auto length = rendered.audio.getNumSamples();
                const analysis::AnalysisWindow window{0.0, 0.0, 0, length};
                AuditionMeasurements measured{
                    measure (rendered.audio, rendered.sampleRate, window, spectrogram), {}, {}};
                if (drumValues)
                {
                    std::vector<std::vector<float>> hits;
                    for (std::size_t drum = 0; drum < audio::numDrums; ++drum)
                        hits.push_back (
                            audio::BuiltinDrumSynthPlugin::renderHit (static_cast<audio::Drum> (drum), *drumValues));
                    measured.drums =
                        analysis::describeDrumKit (hits, audio::BuiltinDrumSynthPlugin::renderHitSampleRate);
                }
                if (!instrument)
                {
                    // The dry signal over the same length (the tail is silence), measured the same way.
                    const auto& reference = session->reference;
                    juce::AudioBuffer<float> dry (2, length);
                    dry.clear();
                    for (int ch = 0; ch < 2; ++ch)
                        dry.copyFrom (ch, 0, reference, ch, 0, std::min (length, reference.getNumSamples()));
                    measured.reference = measure (dry, rendered.sampleRate, window, std::nullopt);
                }

                schema::AnalysisAuditionResult result;
                result.pluginId = info.id;
                result.category = info.category;
                result.preset = preset;
                result.durationSeconds = static_cast<double> (length) / rendered.sampleRate;
                result.sampleRate = std::llround (rendered.sampleRate);
                result.levels = toSchema (measured.output.levels);
                result.spectrum = toSchema (measured.output.spectrum);
                result.description = analysis::describeAnalysis (measured.output.levels, measured.output.spectrum);
                if (!measured.drums.empty())
                    result.description += " " + measured.drums;
                if (measured.reference)
                    result.reference = schema::AuditionReference{
                        toSchema (measured.reference->levels), toSchema (measured.reference->spectrum),
                        analysis::describeAnalysis (measured.reference->levels, measured.reference->spectrum)};
                control.onMessageThread (
                    [&]
                    {
                        result.presets = model::devicePresets (*session->plugin, presetRoots);
                        result.parameters = model::deviceParameters (*session->plugin);
                        if (spectrogram)
                            result.spectrogram =
                                writeSpectrogram (outputs, measured.output.png, *spectrogram, *params.spectrogram);
                    });
                return result;
            };
        },
        ProjectRequirement::none);
}
} // namespace vibe::commands
