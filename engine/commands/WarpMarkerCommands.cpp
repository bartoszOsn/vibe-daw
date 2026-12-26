#include "WarpMarkerCommands.h"

#include "ClipCommandSupport.h"

#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/AudioClipEdits.h"
#include "vibe/model/AudioFiles.h"
#include "vibe/model/ClipLoops.h"
#include "vibe/model/ClipWarp.h"
#include "vibe/model/Clips.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <utility>

namespace vibe::commands
{
namespace
{
namespace sc = vibe::schema::commands;
using namespace clip_support;

std::string text (double value)
{
    return nlohmann::json (std::round (value * 10000.0) / 10000.0).dump();
}

/** The length of the clip's file in seconds, or io_error. */
double requireFileLength (tracktion::WaveAudioClip& clip)
{
    const auto length = clip.getAudioFile().getLength();
    if (!(length > 0.0))
        throw CommandFailure (ErrorCode::ioError, "Cannot read the clip's audio file",
                              nlohmann::json{{"path", clip.getOriginalFile().getFullPathName().toStdString()}});
    return length;
}

bool sameTime (double a, double b)
{
    return std::abs (a - b) < model::sameMarkerSeconds;
}

std::string pathOf (const char* list, std::size_t index)
{
    return "params." + std::string (list) + "[" + std::to_string (index) + "]";
}

/** A marker of the clip after the change, and which of the given ones it is. */
struct MarkerToSet
{
    model::WarpMarker marker;
    std::optional<std::size_t> given;
};

/** The clip's markers with the given ones added or moved, in order. */
std::vector<MarkerToSet> mergedMarkers (tracktion::WaveAudioClip& clip, double sourceBpm,
                                        const std::vector<schema::WarpMarkerInput>& given)
{
    std::vector<MarkerToSet> result;
    for (const auto& marker : model::warpMarkers (clip))
        result.push_back ({marker, std::nullopt});
    const auto existing = result.size();
    const auto now = model::beatMap (sourceBpm, model::warpMarkers (clip));
    const auto fileLength = requireFileLength (clip);

    for (std::size_t i = 0; i < given.size(); ++i)
    {
        const auto time = given[i].sourceTime;
        if (!(time >= 0.0) || !(time < fileLength + model::sameMarkerSeconds)) // also rejects NaN
            throw invalidParam (pathOf ("markers", i) + ".sourceTime",
                                "must lie in the audio file (0 to " + text (fileLength) + " s)");
        const auto beat = given[i].beat.value_or (now.targetAt (time));
        if (!(beat >= 0.0) || !std::isfinite (beat))
            throw invalidParam (pathOf ("markers", i) + ".beat",
                                given[i].beat ? "must be >= 0"
                                              : "is needed: this audio lies before beat 0 of the clip now");
        if (!model::fitsInEdit (clip.edit, {0.0, beat}))
            throw invalidParam (pathOf ("markers", i) + ".beat", "lies beyond the maximum project length (48 hours)");

        // The clip's own markers are sorted by time; at most one is as close as this.
        const auto end = result.begin() + static_cast<std::ptrdiff_t> (existing);
        const auto same =
            std::lower_bound (result.begin(), end, time - model::sameMarkerSeconds,
                              [] (const MarkerToSet& item, double value) { return item.marker.sourceTime <= value; });
        if (same == end || !sameTime (same->marker.sourceTime, time))
            result.push_back ({{time, beat}, i});
        else if (same->given)
            throw invalidParam (pathOf ("markers", i) + ".sourceTime",
                                "is the same time as markers[" + std::to_string (*same->given) + "]");
        else
        {
            same->given = i;
            if (given[i].beat)
                same->marker.beat = beat;
        }
    }
    std::stable_sort (result.begin(), result.end(), [] (const MarkerToSet& a, const MarkerToSet& b)
                      { return a.marker.sourceTime < b.marker.sourceTime; });
    return result;
}

void requireRoomForMarkers (std::size_t count)
{
    if (count > static_cast<std::size_t> (model::maxWarpMarkers))
        throw CommandFailure (ErrorCode::limitExceeded,
                              "A clip cannot have more than " + std::to_string (model::maxWarpMarkers) +
                                  " warp markers",
                              nlohmann::json{{"what", "warpMarkers"}, {"limit", model::maxWarpMarkers}});
}

/** Fails unless both values of the markers increase, within the limits of the tempo between them. */
void requireOrder (const std::vector<MarkerToSet>& markers)
{
    for (std::size_t i = 1; i < markers.size(); ++i)
    {
        const auto& [a, givenA] = markers[i - 1];
        const auto& [b, givenB] = markers[i];
        if (!givenA && !givenB)
            continue; // as before
        const auto path = pathOf ("markers", givenB ? *givenB : *givenA);
        if (sameTime (a.sourceTime, b.sourceTime))
            throw invalidParam (path + ".sourceTime", "two markers are at " + text (b.sourceTime) + " s");
        const auto between = "the markers at " + text (a.sourceTime) + " s (beat " + text (a.beat) + ") and " +
                             text (b.sourceTime) + " s (beat " + text (b.beat) + ")";
        if (!(b.beat > a.beat))
            throw invalidParam (path + ".beat", between + " would cross: a later time needs a later beat");
        const auto bpm = (b.beat - a.beat) / (b.sourceTime - a.sourceTime) * 60.0;
        if (bpm < model::minMarkerBpm || bpm > model::maxMarkerBpm)
            throw invalidParam (path + ".beat", "the audio between " + between + " would be stretched too much: " +
                                                    text (bpm) + " beats per minute of the file; allowed are " +
                                                    text (model::minMarkerBpm) + " to " + text (model::maxMarkerBpm));
    }
}

/** What the clip needs to keep its content while it stays warped. */
model::ContentChange changeOfWarped (tracktion::WaveAudioClip& clip, const audio::TimeMap& next,
                                     const std::string& path)
{
    const auto fileLength = requireFileLength (clip);
    const auto contentEnd = next.targetAt (fileLength);
    // Also for a trimmed clip: the stretched copy is made of the whole file.
    if (!model::fitsInEdit (clip.edit, {0.0, contentEnd}))
        throw invalidParam (path, "the clip's audio would end after the maximum project length (48 hours)");
    if (const auto loop = model::clipLoop (clip))
    {
        if (!(loop->start < contentEnd - model::clipOverlapTolerance))
            throw invalidParam (path, "the clip's loop would begin after the end of the audio (beat " +
                                          text (contentEnd) + ")");
        return {};
    }

    const auto offset = model::offsetBeats (clip);
    const auto span = model::clipSpan (clip);
    const auto length = span.end - span.start;
    const auto endNow = model::contentMap (clip).targetAt (fileLength) * model::beatsPerSecondAt (clip);
    const auto left = contentEnd - offset;
    model::ContentChange change;
    if (left < length - model::clipOverlapTolerance || offset + length > endNow - model::clipOverlapTolerance)
        change.length = left;
    if (change.length && std::abs (*change.length - length) < model::clipOverlapTolerance)
        change.length.reset();
    return change;
}

/** What the clip needs to play the same part of its file without warp. */
model::ContentChange changeToUnwarped (tracktion::WaveAudioClip& clip, const std::string& path)
{
    const auto beatsPerSecond = model::beatsPerSecondAt (clip);
    const auto now = model::contentMap (clip);
    const auto unwarped = [&] (double beat)
    { return std::max (0.0, now.sourceAt (beat / beatsPerSecond)) * beatsPerSecond; };

    model::ContentChange change;
    if (const auto loop = model::clipLoop (clip))
    {
        change.loopStart = unwarped (loop->start);
        change.loopLength = unwarped (loop->start + loop->length) - *change.loopStart;
        change.offset = unwarped (loop->start + loop->offset) - *change.loopStart;
        if (!(*change.loopLength >= model::minClipLoopLengthBeats))
            throw invalidParam (path, "the clip's loop would be " + text (*change.loopLength) +
                                          " beats long; it must be at least " + text (model::minClipLoopLengthBeats) +
                                          " beats");
        return change;
    }
    const auto offset = model::offsetBeats (clip);
    const auto span = model::clipSpan (clip);
    change.offset = unwarped (offset);
    change.length = unwarped (offset + span.end - span.start) - *change.offset;
    return change;
}
} // namespace

void changeMarkedWarp (tracktion::WaveAudioClip& clip, std::optional<double> sourceBpm,
                       const std::vector<model::WarpMarker>& markers, const std::string& path)
{
    const auto change =
        sourceBpm ? changeOfWarped (clip, model::beatMap (*sourceBpm, markers), path) : changeToUnwarped (clip, path);
    if (change.length)
    {
        if (!(*change.length > model::minClipLengthBeats))
            throw invalidParam (path, "the clip would become too short: almost none of its audio would be left");
        const auto start = model::clipSpan (clip).start;
        requireFreeSpan (requireTrackOf (clip), {start, start + *change.length}, &clip, path);
    }
    model::setWarpWithMarkers (clip, sourceBpm, markers, change);
}

void registerWarpMarkerCommands (CommandDispatcher& dispatcher)
{
    dispatcher.registerHandler<sc::ClipSetWarpMarkers> (
        [] (CommandContext& context, const schema::ClipSetWarpMarkersParams& params)
        {
            auto& clip = requireAudioClip (context.requireProject().edit(), params.clipId);
            if (params.markers.empty())
                throw invalidParam ("params.markers", "give at least one marker (clip.removeWarpMarkers removes them)");
            requireRoomForMarkers (params.markers.size());
            const auto current = model::warpSourceBpm (clip);
            // A project tempo has the same range as a source tempo.
            const auto sourceBpm = current.value_or (clip.edit.tempoSequence.getTempo (0)->getBpm());

            const auto merged = mergedMarkers (clip, sourceBpm, params.markers);
            requireRoomForMarkers (merged.size());
            requireOrder (merged);

            std::vector<model::WarpMarker> markers;
            for (const auto& item : merged)
                markers.push_back (item.marker);
            if (current && markers == model::warpMarkers (clip))
                model::retryFailedStretch (clip); // no change, no undo step
            else
                changeMarkedWarp (clip, sourceBpm, markers, "params.markers");
            return schema::ClipSetWarpMarkersResult{model::toSchemaClip (clip)};
        });

    dispatcher.registerHandler<sc::ClipRemoveWarpMarkers> (
        [] (CommandContext& context, const schema::ClipRemoveWarpMarkersParams& params)
        {
            auto& clip = requireAudioClip (context.requireProject().edit(), params.clipId);
            auto markers = model::warpMarkers (clip);
            const auto count = markers.size();
            if (!params.sourceTimes)
                markers.clear();
            else
                for (std::size_t i = 0; i < params.sourceTimes->size(); ++i)
                {
                    const auto time = (*params.sourceTimes)[i];
                    if (std::erase_if (markers,
                                       [time] (const auto& marker) { return sameTime (marker.sourceTime, time); }) == 0)
                        throw invalidParam (pathOf ("sourceTimes", i),
                                            "the clip has no warp marker at " + text (time) + " s");
                }
            if (markers.size() != count)
                changeMarkedWarp (clip, model::warpSourceBpm (clip), markers, "params.sourceTimes");
            return schema::ClipRemoveWarpMarkersResult{model::toSchemaClip (clip)};
        });

    dispatcher.registerHandler<sc::ClipGetWarpMarkers> (
        [] (CommandContext& context, const schema::ClipGetWarpMarkersParams& params)
        {
            schema::ClipGetWarpMarkersResult result;
            for (const auto& marker :
                 model::warpMarkers (requireAudioClip (context.requireProject().edit(), params.clipId)))
                result.markers.push_back (schema::WarpMarker{std::round (marker.sourceTime * 1.0e6) / 1.0e6,
                                                             model::roundBeats (marker.beat)});
            return result;
        });
}
} // namespace vibe::commands
