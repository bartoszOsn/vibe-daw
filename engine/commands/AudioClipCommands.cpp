#include "AudioClipCommands.h"

#include "ClipCommandSupport.h"
#include "GestureSupport.h"

#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/AudioClipEdits.h"
#include "vibe/model/AudioFiles.h"
#include "vibe/model/AudioPeaks.h"
#include "vibe/model/ClipLoops.h"
#include "vibe/model/ClipWarp.h"
#include "vibe/model/ProjectFile.h"
#include "vibe/model/Tracks.h"

#include <algorithm>
#include <cmath>
#include <optional>
#include <stdexcept>
#include <string>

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
            if (params.enabled)
            {
                sourceBpm = params.sourceBpm.value_or (current.value_or (edit.tempoSequence.getTempo (0)->getBpm()));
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
                requireFreeSpan (requireTrackOf (clip), {span.start, span.start + length}, &clip, path);
            }

            model::setClipWarp (clip, sourceBpm);
            return schema::ClipSetWarpResult{model::toSchemaClip (clip)};
        });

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
