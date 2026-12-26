#include "AudioClipCommands.h"

#include "ClipCommandSupport.h"
#include "GestureSupport.h"
#include "WarpMarkerCommands.h"

#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/AudioClipEdits.h"
#include "vibe/model/AudioFiles.h"
#include "vibe/model/AudioPeaks.h"
#include "vibe/model/ClipLoops.h"
#include "vibe/model/ClipWarp.h"
#include "vibe/model/ProjectFile.h"
#include "vibe/model/TempoDetections.h"
#include "vibe/model/Tracks.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

namespace vibe::commands
{
namespace
{
namespace sc = vibe::schema::commands;
using namespace clip_support;

const std::string filePathParam = "params.filePath";

/** clip.getPeaks limits: pointsPerBeat in (0, maxPointsPerBeat], at most maxPeakPoints buckets per call. */
constexpr double maxPointsPerBeat = 1024.0;
constexpr std::int64_t maxPeakPoints = 65536;

/** Most hits in one answer of analysis.detectTransients. */
constexpr std::size_t maxTransients = 5000;

/** Maps an audio file failure: missing file -> not_found and I/O -> io_error (data.path = the file system path);
    unsupported content -> invalid_params (data.path = the parameter, dispatcher convention). */
[[noreturn]] void fail (const model::AudioFileFailure& failure)
{
    switch (failure.error)
    {
    case model::AudioFileError::notFound:
        throw CommandFailure (ErrorCode::notFound, failure.message + ": " + failure.path,
                              nlohmann::json{{"path", failure.path}});
    case model::AudioFileError::unsupported:
        throw invalidParam (filePathParam, failure.message + ": " + failure.path);
    case model::AudioFileError::ioError:
        break;
    }
    throw CommandFailure (ErrorCode::ioError, failure.message, nlohmann::json{{"path", failure.path}});
}

juce::File requireAbsoluteFile (const std::string& path)
{
    if (path.empty() || path.find ('\0') != std::string::npos)
        throw invalidParam (filePathParam, "must be a non-empty absolute file path");
    if (model::absolutePathProblem (path))
        throw invalidParam (filePathParam, "must be an absolute file path ('~' is not expanded): " + path);
    return juce::File (toJuceString (path));
}

/** Clip name: the file name without extension (at most maxClipNameLength characters), or `fallback` if blank. */
juce::String clipNameFor (const juce::File& file, const juce::String& fallback)
{
    const auto name = file.getFileNameWithoutExtension().substring (0, model::maxClipNameLength);
    return model::clipNameProblem (name) ? fallback : name;
}

/** The outcome of the tempo detection of `file`: still_detecting if it is not known yet and must not be waited for. */
std::shared_ptr<const model::TempoDetections::Outcome> requireTempo (CommandContext& context, const juce::File& file)
{
    auto outcome = context.tempoDetections().get (file);
    if (outcome == nullptr)
        throw CommandFailure (ErrorCode::stillDetecting,
                              "The tempo of the audio file is still being detected; try again in some seconds",
                              nlohmann::json{{"path", file.getFullPathName().toStdString()}});
    return outcome;
}

double roundTo (double value, double steps)
{
    return std::round (value * steps) / steps;
}

schema::AnalysisDetectTempoResult toSchema (const analysis::TempoDetection& detection, bool includeBeats)
{
    schema::AnalysisDetectTempoResult result;
    result.confidence = roundTo (detection.confidence, 100.0);
    if (detection.bpm > 0.0)
    {
        result.bpm = roundTo (detection.bpm, 1000.0);
        result.alternatives.emplace();
        for (const auto& other : detection.alternatives)
            result.alternatives->push_back (
                schema::TempoAlternative{roundTo (other.bpm, 1000.0), roundTo (other.confidence, 100.0)});
        result.drift =
            schema::TempoDrift{roundTo (detection.driftPercent(), 100.0), roundTo (detection.slowestBpm, 1000.0),
                               roundTo (detection.fastestBpm, 1000.0)};
    }
    if (includeBeats)
    {
        result.beats.emplace();
        for (const auto beat : detection.beats)
            result.beats->push_back (roundTo (beat, 10000.0));
    }
    return result;
}

/** A file to listen to, and what was heard. */
struct Recording
{
    tracktion::WaveAudioClip* clip = nullptr; ///< if it was given
    std::shared_ptr<const model::TempoDetections::Outcome> outcome;

    [[nodiscard]] const analysis::TempoDetection& detection() const
    {
        return std::get<analysis::TempoDetection> (*outcome);
    }
};

/** Of either a file or a clip; fails if it could not be listened to. */
Recording requireRecording (CommandContext& context, const std::optional<std::string>& filePath,
                            const std::optional<std::string>& clipId)
{
    if (filePath.has_value() == clipId.has_value())
        throw invalidParam (filePath ? "params.clipId" : filePathParam, "give either filePath or clipId");
    Recording recording;
    juce::File file;
    if (filePath)
        file = requireAbsoluteFile (*filePath);
    else
    {
        // T-132: these commands do not need a project in general, so the dispatcher does not check it.
        if (const auto expected = context.expectedProjectGeneration();
            expected && *expected != context.projectGeneration())
            throw CommandFailure (ErrorCode::projectChanged,
                                  "Another project or version was opened before the clip's file was analysed");
        recording.clip = &requireAudioClip (context.requireProject().edit(), *clipId);
        file = recording.clip->getOriginalFile();
    }
    recording.outcome = requireTempo (context, file);
    if (const auto* problem = std::get_if<model::AudioFileFailure> (recording.outcome.get()))
        fail (*problem);
    return recording;
}

/** T-134: the hits in the asked range; for a clip by default those in the part of the file it plays. */
schema::AnalysisDetectTransientsResult transientsOf (const Recording& recording,
                                                     const schema::AnalysisDetectTransientsParams& params)
{
    constexpr double tolerance = 1.0e-6; // seconds; a hit at the very start of the clip belongs to it
    auto start = 0.0, end = std::numeric_limits<double>::infinity();
    std::optional<audio::TimeMap> toContent;
    double beatsPerSecond = 0.0;
    if (auto* const clip = recording.clip)
    {
        toContent = model::contentMap (*clip);
        beatsPerSecond = model::beatsPerSecondAt (*clip);
        const auto loop = model::clipLoop (*clip);
        const auto span = model::clipSpan (*clip);
        const auto from = loop ? loop->start : model::offsetBeats (*clip);
        const auto to = from + (loop ? loop->length : span.end - span.start);
        start = toContent->sourceAt (from / beatsPerSecond) - tolerance;
        end = toContent->sourceAt (to / beatsPerSecond) - tolerance;
    }
    start = params.start.value_or (start);
    end = params.end.value_or (end);
    if (!(end > start))
        throw invalidParam (params.end ? "params.end" : "params.start",
                            "the range is empty: end must be greater than start");

    schema::AnalysisDetectTransientsResult result;
    for (const auto& hit : recording.detection().transients)
    {
        const auto time = roundTo (hit.time, 10000.0);
        if (time < start || time >= end || roundTo (hit.strength, 100.0) < params.minStrength.value_or (0.0))
            continue;
        if (result.transients.size() >= maxTransients)
        {
            result.nextStart = time;
            break;
        }
        schema::Transient item;
        item.time = time;
        item.strength = roundTo (hit.strength, 100.0);
        if (toContent)
            item.beat = roundTo (toContent->targetAt (hit.time) * beatsPerSecond, 10000.0);
        result.transients.push_back (item);
    }
    return result;
}

/** The source tempo of a clip that is warped for the first time without one. */
struct DefaultSourceBpm
{
    double bpm = 0.0;
    bool detected = false; ///< in its file; otherwise it is the project's tempo
};

/** The tempo detected in the clip's file, or the project's if there is none to rely on. Which of the detected tempo,
   its half and its double is right cannot be told, so the one closest to the project's tempo is taken: the beats stay
   on the grid with each of them, and the audio is stretched least (ADR T-133-4). */
DefaultSourceBpm defaultSourceBpm (CommandContext& context, tracktion::WaveAudioClip& clip)
{
    const auto projectBpm = clip.edit.tempoSequence.getTempo (0)->getBpm();
    const auto outcome = requireTempo (context, clip.getOriginalFile());
    const auto* detection = std::get_if<analysis::TempoDetection> (outcome.get());
    if (detection == nullptr || detection->confidence < analysis::reliableConfidence)
        return {projectBpm, false};
    auto best = detection->bpm;
    for (const auto factor : {0.5, 2.0})
    {
        const auto octaves = [projectBpm] (double bpm) { return std::abs (std::log2 (bpm / projectBpm)); };
        constexpr double tie = 1.0e-6; // then the detected one
        if (octaves (detection->bpm * factor) < octaves (best) - tie)
            best = detection->bpm * factor;
    }
    // If the project's tempo fits the beats as well, the clip was made for it.
    if (detection->fits (projectBpm * detection->bpm / best))
        return {projectBpm, false};
    return {best, true};
}
} // namespace

void registerAudioClipCommands (CommandDispatcher& dispatcher)
{
    dispatcher.registerHandler<sc::ClipImportAudio> (
        [] (CommandContext& context, const schema::ClipImportAudioParams& params)
        {
            auto& project = context.requireProject();
            auto& edit = project.edit();
            auto& track = requireAudioTrack (edit, params.trackId, "params.trackId");
            const auto source = requireAbsoluteFile (params.filePath);

            // Validate everything before anything is written: the header gives the length for the overlap check.
            auto probed = model::probeAudioFile (source);
            if (const auto* problem = std::get_if<model::AudioFileFailure> (&probed))
                fail (*problem);
            const auto lengthSeconds = std::get<model::AudioFileInfo> (probed).lengthInSeconds();
            requireFreeSpan (track, model::audioClipSpan (edit, params.start, lengthSeconds), nullptr, "params.start");
            requireRoomForClip (track);

            auto stored = model::storeAudioFile (project, source, [&context] (const std::function<void()>& work)
                                                 { context.runInBackground (work); });
            if (const auto* problem = std::get_if<model::AudioFileFailure> (&stored))
                fail (*problem);
            const auto& file = std::get<model::StoredAudioFile> (stored);
            context.tempoDetections().shareOutcome (source, file.file); // T-212: clip.setWarp in the same batch

            // The stored copy is what plays; recheck in case the source changed since it was probed.
            if (file.info.lengthInSeconds() != lengthSeconds)
                requireFreeSpan (track, model::audioClipSpan (edit, params.start, file.info.lengthInSeconds()), nullptr,
                                 "params.start");

            const auto clip = model::insertAudioClip (track, clipNameFor (source, track.getName()), file, params.start);
            if (clip == nullptr)
                throw std::runtime_error ("Tracktion did not create the audio clip");

            return schema::ClipImportAudioResult{model::toSchemaClip (*clip)};
        });

    // T-022: audio clip properties. Each validates first and records nothing if the value does not change.
    dispatcher.registerHandler<sc::ClipSetGain> (
        [] (CommandContext& context, const schema::ClipSetGainParams& params)
        {
            auto& clip = requireAudioClip (context.requireProject().edit(), params.clipId);
            // -70..24 dB is enforced by the schema; checked again so the model never sees another value.
            if (!(params.gainDb >= model::minClipGainDb && params.gainDb <= model::maxClipGainDb))
                throw invalidParam ("params.gainDb", "must be between -70 and 24 dB");

            // T-101: an optional `gesture` applies the gain live.
            gesture_support::applyChange (
                context, params.gesture, sc::ClipSetGain::name, "clip:" + params.clipId + ":gain",
                [&] { return model::storedValuesUndoRecorder (clip.edit, {model::clipGainValue (clip)}); },
                [&] (model::ChangeMode mode)
                {
                    if (params.gainDb != model::clipGainDb (clip))
                        model::setClipGainDb (clip, params.gainDb, mode);
                });
            return schema::ClipSetGainResult{model::toSchemaClip (clip)};
        });

    dispatcher.registerHandler<sc::ClipSetFades> (
        [] (CommandContext& context, const schema::ClipSetFadesParams& params)
        {
            auto& clip = requireAudioClip (context.requireProject().edit(), params.clipId);
            const auto reported = model::toSchemaClip (clip);
            const auto current = model::fadeBeats (clip);

            model::FadeBeats fades = current;
            if (params.fadeIn)
                fades.in = *params.fadeIn;
            if (params.fadeOut)
                fades.out = *params.fadeOut;
            if (!(fades.in >= 0.0) || !(fades.out >= 0.0)) // schema minimum; also rejects NaN
                throw invalidParam (params.fadeIn && !(fades.in >= 0.0) ? "params.fadeIn" : "params.fadeOut",
                                    "must be >= 0");
            if (fades.in + fades.out > reported.length + model::clipOverlapTolerance)
                throw invalidParam (params.fadeOut ? "params.fadeOut" : "params.fadeIn",
                                    "fade-in (" + std::to_string (fades.in) + ") + fade-out (" +
                                        std::to_string (fades.out) + ") is longer than the clip (" +
                                        std::to_string (reported.length) + " beats)");

            const bool inChanged = params.fadeIn && *params.fadeIn != *reported.fadeIn;
            const bool outChanged = params.fadeOut && *params.fadeOut != *reported.fadeOut;
            // T-101: an optional `gesture` applies the fades live (one gesture may move either fade).
            gesture_support::applyChange (
                context, params.gesture, sc::ClipSetFades::name, "clip:" + params.clipId + ":fades",
                [&] { return model::storedValuesUndoRecorder (clip.edit, model::fadeValues (clip)); },
                [&] (model::ChangeMode mode)
                {
                    if (inChanged || outChanged)
                        model::setFades (
                            clip, {inChanged ? fades.in : current.in, outChanged ? fades.out : current.out}, mode);
                });
            return schema::ClipSetFadesResult{model::toSchemaClip (clip)};
        });

    dispatcher.registerHandler<sc::ClipSetOffset> (
        [] (CommandContext& context, const schema::ClipSetOffsetParams& params)
        {
            auto& clip = requireAudioClip (context.requireProject().edit(), params.clipId);
            const auto reported = model::toSchemaClip (clip);
            if (!(params.offset >= 0.0))
                throw invalidParam ("params.offset", "must be >= 0");
            if (params.offset == *reported.offset)
                return schema::ClipSetOffsetResult{reported}; // no change, no undo step

            if (const auto loop = model::clipLoop (clip)) // T-120: the place in the loop where the clip starts
            {
                const auto loopEnd = loop->start + loop->length;
                if (!(params.offset >= reported.loop->start && params.offset < loopEnd - model::clipOverlapTolerance))
                    throw invalidParam ("params.offset", "must lie in the clip's loop (from " +
                                                             std::to_string (loop->start) + " to before " +
                                                             std::to_string (loopEnd) + " beats)");
                model::setOffset (clip, std::max (0.0, params.offset - loop->start), std::nullopt);
                return schema::ClipSetOffsetResult{model::toSchemaClip (clip)};
            }

            // The clip keeps its length unless it would then play past the end of the file.
            std::optional<double> newLength;
            if (const auto sourceSeconds = model::sourceLengthSeconds (clip))
            {
                const auto sourceBeats = *sourceSeconds * model::beatsPerSecondAt (clip);
                if (!(params.offset < sourceBeats - model::clipOverlapTolerance))
                    throw invalidParam ("params.offset", "must be less than the length of the audio file (" +
                                                             std::to_string (sourceBeats) + " beats)");
                const auto span = model::clipSpan (clip);
                if (params.offset + (span.end - span.start) > sourceBeats)
                {
                    // T-094: the shortened clip must stay a real clip, as clip.split requires of its parts.
                    newLength = sourceBeats - params.offset;
                    if (!(*newLength > model::minClipLengthBeats))
                        throw invalidParam ("params.offset", "would leave " + std::to_string (*newLength) +
                                                                 " beats of audio; the clip must stay longer than " +
                                                                 std::to_string (model::minClipLengthBeats) + " beats");
                }
            }

            model::setOffset (clip, params.offset, newLength);
            return schema::ClipSetOffsetResult{model::toSchemaClip (clip)};
        });

    // T-132: warp; model in docs/decisions/T-132.md.
    dispatcher.registerHandler<sc::ClipSetWarp> (
        [] (CommandContext& context, const schema::ClipSetWarpParams& params)
        {
            auto& edit = context.requireProject().edit();
            auto& clip = requireAudioClip (edit, params.clipId);
            const auto current = model::warpSourceBpm (clip);

            std::optional<double> sourceBpm;
            bool detected = false;
            if (params.enabled)
            {
                if (params.sourceBpm || current)
                    sourceBpm = params.sourceBpm ? params.sourceBpm : current;
                else
                {
                    const auto found = defaultSourceBpm (context, clip);
                    sourceBpm = found.bpm;
                    detected = found.detected;
                }
                // Enforced by the schema; checked again so the model never sees another value (also rejects NaN).
                if (!(*sourceBpm >= model::minSourceBpm && *sourceBpm <= model::maxSourceBpm))
                    throw invalidParam ("params.sourceBpm", "must be between 20 and 999 BPM");
            }
            else if (params.sourceBpm)
                throw invalidParam ("params.sourceBpm", "cannot be set while switching the warp off");
            if (sourceBpm == current)
            {
                model::retryFailedStretch (clip);
                return schema::ClipSetWarpResult{model::toSchemaClip (clip)}; // no change, no undo step
            }

            const std::string path = params.sourceBpm ? "params.sourceBpm" : "params.enabled";
            if (const auto markers = model::warpMarkers (clip); !markers.empty()) // T-134
            {
                changeMarkedWarp (clip, sourceBpm, sourceBpm ? markers : std::vector<model::WarpMarker>{}, path);
                return schema::ClipSetWarpResult{model::toSchemaClip (clip)};
            }
            const auto factor = model::warpBeatsFactor (clip, sourceBpm);
            if (const auto loop = model::clipLoop (clip))
            {
                if (!(loop->length * factor >= model::minClipLoopLengthBeats))
                    throw invalidParam (path, "the clip's loop would be " + std::to_string (loop->length * factor) +
                                                  " beats long; it must be at least " +
                                                  std::to_string (model::minClipLoopLengthBeats) + " beats");
            }
            else
            {
                const auto span = model::clipSpan (clip);
                const auto length = (span.end - span.start) * factor;
                if (!(length > model::minClipLengthBeats))
                    throw invalidParam (path, "the clip would become too short");
                try
                {
                    requireFreeSpan (requireTrackOf (clip), {span.start, span.start + length}, &clip, path);
                }
                catch (CommandFailure& failure)
                {
                    if (!detected)
                        throw;
                    // The caller did not ask for this tempo and could not know why the clip gets longer.
                    const nlohmann::json bpm = roundTo (*sourceBpm, 1000.0);
                    failure.data["detectedBpm"] = bpm;
                    failure.data["newLength"] = length;
                    throw CommandFailure (failure.code,
                                          std::string (failure.what()) + ". The tempo detected in the file is " +
                                              bpm.dump() + " BPM, which makes the clip " +
                                              nlohmann::json (roundTo (length, 1000.0)).dump() +
                                              " beats long: make room for it, or pass another sourceBpm",
                                          failure.data);
                }
            }

            model::setClipWarp (clip, sourceBpm);
            return schema::ClipSetWarpResult{model::toSchemaClip (clip)};
        });

    // T-133: the clip's pitch.
    dispatcher.registerHandler<sc::ClipSetPitch> (
        [] (CommandContext& context, const schema::ClipSetPitchParams& params)
        {
            auto& clip = requireAudioClip (context.requireProject().edit(), params.clipId);
            const auto cents = params.cents.value_or (0.0);
            // Enforced by the schema; checked again so the model never sees another value (also rejects NaN).
            if (!(std::abs (static_cast<double> (params.semitones)) <= model::maxPitchSemitones))
                throw invalidParam ("params.semitones", "must be between -24 and 24");
            if (!(std::abs (cents) <= model::maxPitchCents))
                throw invalidParam ("params.cents", "must be between -50 and 50");
            const model::ClipPitch pitch{static_cast<int> (params.semitones), cents};

            gesture_support::applyChange (
                context, params.gesture, sc::ClipSetPitch::name, "clip:" + params.clipId + ":pitch",
                [&] { return model::storedValuesUndoRecorder (clip.edit, model::pitchValues (clip)); },
                [&] (model::ChangeMode mode)
                {
                    if (pitch != model::clipPitch (clip))
                        model::setClipPitch (clip, pitch, mode);
                    else
                        model::retryFailedStretch (clip);
                });
            return schema::ClipSetPitchResult{model::toSchemaClip (clip)};
        });

    // T-133: the tempo of a file (query). The work is done on a thread of its own, see TempoDetections.
    dispatcher.registerHandler<sc::AnalysisDetectTempo> (
        [] (CommandContext& context, const schema::AnalysisDetectTempoParams& params)
        {
            const auto recording = requireRecording (context, params.filePath, params.clipId);
            return toSchema (recording.detection(), params.includeBeats.value_or (true));
        },
        ProjectRequirement::none);

    // T-134: the hits of a file (query), found together with its tempo.
    dispatcher.registerHandler<sc::AnalysisDetectTransients> (
        [] (CommandContext& context, const schema::AnalysisDetectTransientsParams& params)
        {
            const auto recording = requireRecording (context, params.filePath, params.clipId);
            return transientsOf (recording, params);
        },
        ProjectRequirement::none);

    // T-023: waveform peaks (query). The file is read once into the engine's in-memory peak cache.
    dispatcher.registerHandler<sc::ClipGetPeaks> (
        [] (CommandContext& context, const schema::ClipGetPeaksParams& params)
        {
            auto& clip = requireAudioClip (context.requireProject().edit(), params.clipId);
            const bool loopOnly = params.loopOnly.value_or (false);
            const auto loop = model::toSchemaLoop (clip);
            if (loopOnly && !loop)
                throw invalidParam ("params.loopOnly", "the clip is not looped (see clip.setLoop)");
            if (!(params.pointsPerBeat > 0.0 && params.pointsPerBeat <= maxPointsPerBeat))
                throw invalidParam ("params.pointsPerBeat", "must be greater than 0 and at most 1024");

            const auto lengthBeats = loopOnly ? loop->length : model::toSchemaClip (clip).length;
            const auto points = model::peakPointCount (lengthBeats, params.pointsPerBeat);
            if (points > maxPeakPoints)
                throw invalidParam ("params.pointsPerBeat", "the result would have " + std::to_string (points) +
                                                                " points, more than " + std::to_string (maxPeakPoints) +
                                                                "; use a smaller pointsPerBeat");

            const auto file = clip.getAudioFile().getFile();
            auto cached = context.peakCache().get (file);
            if (const auto* failure = std::get_if<model::AudioFileFailure> (&cached))
                throw CommandFailure (ErrorCode::ioError, "Cannot read the clip's audio file: " + failure->message,
                                      nlohmann::json{{"path", failure->path}});
            const auto& summary = *std::get<std::shared_ptr<const model::PeakSummary>> (cached);

            const auto peaks = loopOnly ? model::clipLoopPeaks (clip, summary, params.pointsPerBeat, points)
                                        : model::clipPeaks (clip, summary, params.pointsPerBeat, points);
            schema::ClipGetPeaksResult result;
            result.clipId = params.clipId;
            result.pointsPerBeat = params.pointsPerBeat;
            result.points = peaks.points;
            for (std::size_t ch = 0; ch < peaks.minima.size(); ++ch)
                result.channels.push_back (schema::PeakChannel{peaks.minima[ch], peaks.maxima[ch]});
            return result;
        });
}
} // namespace vibe::commands
