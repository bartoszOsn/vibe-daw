#include "AnalysisCommands.h"

#include "vibe/analysis/AnalysisDescription.h"
#include "vibe/analysis/AnalysisRender.h"
#include "vibe/analysis/LevelStats.h"
#include "vibe/analysis/Spectrogram.h"
#include "vibe/analysis/SpectrumStats.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/Clips.h"
#include "vibe/model/Tracks.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <future>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace vibe::commands
{
namespace
{
namespace sc = vibe::schema::commands;

/** Sample rate of every analysis render (T-063). */
constexpr double analyzeSampleRate = 48000.0;

/** Longest range a client may analyse, in seconds of song time (the render and its analysis are held in memory and
    take a few seconds per minute in a Release build). Longer material is analysed in parts. */
constexpr double maxAnalyzeRangeSeconds = 10.0 * 60.0;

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
        if (model::findTrack (edit, id) == nullptr)
            throw invalidParam ("params.trackIds[" + std::to_string (i) + "]",
                                "no track has the id \"" + id + "\" (see project.get)");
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
                                      " s long; at most 600 s (10 minutes) can be analysed at once, pass start and "
                                      "end to analyse it in parts");
    return range;
}

/** Runs `work` on a worker thread while the message thread keeps dispatching messages (a nested dispatch loop, as
    renderToWav does), so the app stays responsive during long analyses (ADR-079: run the DSP off the message
    thread). The RPC server does not start other commands meanwhile (it serialises commands, ADR-012). */
template <typename Work>
auto runOffMessageThread (Work&& work)
{
    auto future = std::async (std::launch::async, std::forward<Work> (work));
    while (future.wait_for (std::chrono::milliseconds (0)) != std::future_status::ready)
        juce::MessageManager::getInstance()->runDispatchLoopUntil (5);
    return future.get();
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
} // namespace

void registerAnalysisCommands (CommandDispatcher& dispatcher)
{
    dispatcher.registerHandler<sc::AnalysisAnalyze> (
        [] (CommandContext& context, const schema::AnalysisAnalyzeParams& params)
        {
            auto& project = context.requireProject();
            auto& edit = project.edit();

            const auto target = targetFromParams (edit, params);
            const auto range = rangeFromParams (edit, params);

            std::optional<analysis::SpectrogramOptions> spectrogram;
            if (params.spectrogram)
            {
                // Sizes are range-checked by the schema (minimum/maximum) when the params are parsed.
                analysis::SpectrogramOptions options;
                options.width = static_cast<int> (params.spectrogram->width.value_or (defaultSpectrogramWidth));
                options.height = static_cast<int> (params.spectrogram->height.value_or (defaultSpectrogramHeight));
                options.startSeconds = model::beatsToTime (edit, range.start).inSeconds();
                spectrogram = options;
            }

            // Render the range with context around it (analysisWindow), then measure only the range itself.
            const auto window = analysis::analysisWindow (project, range.start, range.end, analyzeSampleRate);
            auto& outputs = context.analysisOutputs();
            analysis::AnalysisRenderOptions renderOptions;
            renderOptions.sampleRate = analyzeSampleRate;
            if (outputs.ensureFolder())
                renderOptions.scratchFolder = outputs.folder();
            const auto rendered = analysis::renderForAnalysis (project, target.render, window.renderStartBeat,
                                                               window.renderEndBeat, renderOptions);
            switch (rendered.error)
            {
            case analysis::AnalysisRenderError::none:
                break;
            case analysis::AnalysisRenderError::invalidTarget:
                throw invalidParam ("params.trackIds", rendered.message);
            case analysis::AnalysisRenderError::invalidRange:
            case analysis::AnalysisRenderError::invalidArgument:
                throw invalidParam ("params", rendered.message);
            case analysis::AnalysisRenderError::renderFailed:
                throw CommandFailure (ErrorCode::internalError, "The analysis render failed: " + rendered.message);
            }
            if (window.offset + window.length > rendered.audio.getNumSamples() || window.length < 1)
                throw CommandFailure (ErrorCode::internalError, "The analysis render is shorter than the range");

            const auto measured = runOffMessageThread (
                [&] { return measure (rendered.audio, rendered.sampleRate, window, spectrogram); });

            schema::AnalysisAnalyzeResult result;
            result.target = params.target.value_or (schema::AnalysisTargetKind::master);
            result.trackIds = target.reportedIds;
            result.start = range.start;
            result.end = range.end;
            result.durationSeconds = static_cast<double> (window.length) / rendered.sampleRate;
            result.sampleRate = std::llround (rendered.sampleRate);
            result.levels = toSchema (measured.levels);
            result.spectrum = toSchema (measured.spectrum);
            result.description = analysis::describeAnalysis (measured.levels, measured.spectrum);

            if (spectrogram)
            {
                const auto file = outputs.write (measured.png, "spectrogram", "png");
                if (file == juce::File{})
                    throw CommandFailure (ErrorCode::ioError,
                                          "Cannot write the spectrogram into " +
                                              outputs.folder().getFullPathName().toStdString(),
                                          nlohmann::json{{"path", outputs.folder().getFullPathName().toStdString()}});
                schema::AnalysisSpectrogram image;
                image.path = file.getFullPathName().toStdString();
                image.width = spectrogram->width;
                image.height = spectrogram->height;
                image.byteSize = static_cast<std::int64_t> (measured.png.getSize());
                if (params.spectrogram->base64.value_or (false))
                    image.base64 =
                        juce::Base64::toBase64 (measured.png.getData(), measured.png.getSize()).toStdString();
                result.spectrogram = std::move (image);
            }
            return result;
        });
}
} // namespace vibe::commands
