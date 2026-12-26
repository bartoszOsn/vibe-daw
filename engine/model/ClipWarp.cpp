#include "vibe/model/ClipWarp.h"

#include "vibe/EngineHost.h"
#include "vibe/model/AudioClipEdits.h"
#include "vibe/model/Clips.h"
#include "vibe/model/Tracks.h"
#include "vibe/model/WarpMarkers.h"

#include <algorithm>
#include <cmath>
#include <utility>

#include "tracktion_WarpedPlayback.h" // cmake/patches

namespace vibe::model
{
namespace
{
const juce::Identifier& sourceBpmProperty()
{
    static const juce::Identifier property{"vibeWarpSourceBpm"};
    return property;
}

const juce::Identifier& pitchSemitonesProperty()
{
    static const juce::Identifier property{"vibePitchSemitones"};
    return property;
}

const juce::Identifier& pitchCentsProperty()
{
    static const juce::Identifier property{"vibePitchCents"};
    return property;
}

/** Whether the clip may need another file than its own. */
bool isWarpedOrPitched (const tracktion::Clip& clip)
{
    return warpSourceBpm (clip).has_value() || clipPitch (clip).isShifted();
}

tracktion::TimeDuration seconds (double value)
{
    return tracktion::TimeDuration::fromSeconds (value);
}

/** The stretched copy the clip needs, or nullopt if it plays its file as it is. */
std::optional<StretchRequest> stretchRequest (tracktion::WaveAudioClip& clip)
{
    if (!isWarpedOrPitched (clip))
        return std::nullopt;
    const auto pitch = clipPitch (clip);
    auto stretch = contentStretch (clip);
    if (!(stretch > 0.0) || !std::isfinite (stretch))
        return std::nullopt;
    std::vector<audio::TimeMapPoint> map;
    if (!warpMarkers (clip).empty())
    {
        const auto length = clip.getAudioFile().getLength();
        if (!(length > 0.0))
            return std::nullopt; // cannot be read
        // Markers that change nothing need no copy of their own. 1 microsecond is a small part of a sample.
        constexpr double tolerance = 1.0e-6;
        map = contentMap (clip).simplified (length, tolerance);
        if (map.size() == 2 && std::abs (map.front().target) <= tolerance)
        {
            if (std::abs (map.back().target - length * stretch) > tolerance)
                stretch = map.back().target / length;
            map.clear();
        }
    }
    // Tempo arithmetic is inexact; 1e-9 is far below one sample over the longest clip.
    if (map.empty() && std::abs (stretch - 1.0) < 1.0e-9)
    {
        if (!pitch.isShifted())
            return std::nullopt;
        stretch = 1.0;
    }
    const auto file = clip.getOriginalFile();
    if (!file.existsAsFile())
        return std::nullopt; // plays silence, as without warp
    return StretchRequest{file, stretch, pitch.semitones + pitch.cents / 100.0, std::move (map)};
}

template <typename Callback>
void forEachAudioClip (tracktion::Edit& edit, Callback&& callback)
{
    for (auto* track : arrangementTracks (edit))
        for (auto* clip : track->getClips())
            if (auto* audioClip = dynamic_cast<tracktion::WaveAudioClip*> (clip))
                callback (*audioClip);
}

std::vector<StretchRequest> stretchRequests (tracktion::Edit& edit)
{
    std::vector<StretchRequest> requests;
    forEachAudioClip (edit,
                      [&requests] (tracktion::WaveAudioClip& clip)
                      {
                          if (auto request = stretchRequest (clip))
                              requests.push_back (std::move (*request));
                      });
    return requests;
}

/** Fills `state` and `error` of Clip.warp and Clip.pitch. */
template <typename Result>
void addStretchState (tracktion::WaveAudioClip& clip, Result& result)
{
    result.state = schema::ClipWarpState::ready;
    auto* cache = stretchedAudioCache (clip.edit.engine);
    if (cache == nullptr)
        return;
    if (const auto request = stretchRequest (clip))
    {
        const auto status = cache->status (*request);
        if (status.state == StretchStatus::State::stretching)
            result.state = schema::ClipWarpState::stretching;
        else if (status.state == StretchStatus::State::failed)
        {
            result.state = schema::ClipWarpState::failed;
            result.error = status.error;
        }
    }
}

/** Song beats per second of the file, with this source tempo (nullopt: not warped). */
double beatsPerFileSecond (tracktion::WaveAudioClip& clip, std::optional<double> sourceBpm)
{
    return sourceBpm ? *sourceBpm / 60.0 : beatsPerSecondAt (clip);
}
} // namespace

std::optional<double> warpSourceBpm (const tracktion::Clip& clip)
{
    if (!clip.state.hasProperty (sourceBpmProperty()))
        return std::nullopt;
    const auto bpm = static_cast<double> (clip.state.getProperty (sourceBpmProperty()));
    // Only a damaged project file has other values.
    if (!(bpm >= minSourceBpm && bpm <= maxSourceBpm))
        return std::nullopt;
    return bpm;
}

void setWarpSourceBpm (tracktion::WaveAudioClip& clip, std::optional<double> sourceBpm)
{
    if (sourceBpm)
        clip.state.setProperty (sourceBpmProperty(), *sourceBpm, &clip.edit.getUndoManager());
    else
        clip.state.removeProperty (sourceBpmProperty(), &clip.edit.getUndoManager());
}

std::optional<schema::ClipWarp> toSchemaWarp (tracktion::WaveAudioClip& clip)
{
    const auto bpm = warpSourceBpm (clip);
    if (!bpm)
        return std::nullopt;
    schema::ClipWarp result;
    result.sourceBpm = *bpm;
    if (const auto markers = warpMarkers (clip); !markers.empty())
    {
        result.markerCount = static_cast<std::int64_t> (markers.size());
        result.markersHash = warpMarkersHash (markers);
    }
    addStretchState (clip, result);
    return result;
}

ClipPitch clipPitch (const tracktion::Clip& clip)
{
    const auto semitones = static_cast<double> (clip.state.getProperty (pitchSemitonesProperty(), 0.0));
    const auto cents = static_cast<double> (clip.state.getProperty (pitchCentsProperty(), 0.0));
    // Only a damaged project file has other values.
    if (!(std::abs (semitones) <= maxPitchSemitones) || !(std::abs (cents) <= maxPitchCents))
        return {};
    return {static_cast<int> (std::lround (semitones)), cents};
}

std::vector<StoredValue> pitchValues (tracktion::WaveAudioClip& clip)
{
    return {StoredValue{clip.state, pitchSemitonesProperty()}, StoredValue{clip.state, pitchCentsProperty()}};
}

void setClipPitch (tracktion::WaveAudioClip& clip, const ClipPitch& pitch, ChangeMode mode)
{
    auto* undoManager = undoManagerFor (clip.edit, mode);
    const auto set = [&] (const juce::Identifier& property, const juce::var& value, bool isDefault)
    {
        if (isDefault)
            clip.state.removeProperty (property, undoManager);
        else
            clip.state.setProperty (property, value, undoManager);
    };
    set (pitchSemitonesProperty(), pitch.semitones, pitch.semitones == 0);
    set (pitchCentsProperty(), pitch.cents, juce::exactlyEqual (pitch.cents, 0.0));
}

std::optional<schema::ClipPitch> toSchemaPitch (tracktion::WaveAudioClip& clip)
{
    const auto pitch = clipPitch (clip);
    if (!pitch.isShifted())
        return std::nullopt;
    schema::ClipPitch result;
    result.semitones = pitch.semitones;
    result.cents = pitch.cents;
    addStretchState (clip, result);
    return result;
}

void retryFailedStretch (tracktion::WaveAudioClip& clip)
{
    if (auto* cache = stretchedAudioCache (clip.edit.engine))
        if (const auto request = stretchRequest (clip))
            cache->retry (*request);
}

double contentStretch (tracktion::WaveAudioClip& clip)
{
    const auto bpm = warpSourceBpm (clip);
    return bpm ? *bpm / 60.0 / beatsPerSecondAt (clip) : 1.0;
}

double warpBeatsFactor (tracktion::WaveAudioClip& clip, std::optional<double> sourceBpm)
{
    return beatsPerFileSecond (clip, sourceBpm) / beatsPerFileSecond (clip, warpSourceBpm (clip));
}

void setClipWarp (tracktion::WaveAudioClip& clip, std::optional<double> sourceBpm)
{
    const auto factor = warpBeatsFactor (clip, sourceBpm);
    auto* undoManager = &clip.edit.getUndoManager();
    setWarpSourceBpm (clip, sourceBpm);

    if (std::abs (factor - 1.0) < 1.0e-12)
        return; // nothing moves, e.g. switched on with the project tempo

    auto position = clip.getPosition();
    position.offset = position.offset * factor;
    if (clip.isLooping())
    {
        const auto loop = clip.getLoopRange();
        clip.state.setProperty (tracktion::IDs::loopStart, loop.getStart().inSeconds() * factor, undoManager);
        clip.state.setProperty (tracktion::IDs::loopLength, loop.getLength().inSeconds() * factor, undoManager);
    }
    else
    {
        const auto span = clipSpan (clip);
        position.time = position.time.withEnd (beatsToTime (clip.edit, span.start + (span.end - span.start) * factor));
    }
    clip.setPosition (position);
}

std::vector<StoredWarpedClip> storedWarpedClips (tracktion::Edit& edit)
{
    std::vector<StoredWarpedClip> result;
    forEachAudioClip (edit,
                      [&result] (tracktion::WaveAudioClip& clip)
                      {
                          if (!warpSourceBpm (clip))
                              return;
                          const auto span = clipSpan (clip);
                          const auto beatsPerSecond = beatsPerSecondAt (clip);
                          StoredWarpedClip stored;
                          stored.clip = &clip;
                          stored.clipStart = span.start;
                          stored.clipEnd = span.end;
                          stored.offset = clip.getPosition().getOffset().inSeconds() * beatsPerSecond;
                          stored.beatsPerSecond = beatsPerSecond;
                          if (clip.isLooping())
                          {
                              const auto loop = clip.getLoopRange();
                              stored.loopStart = loop.getStart().inSeconds() * beatsPerSecond;
                              stored.loopLength = loop.getLength().inSeconds() * beatsPerSecond;
                          }
                          result.push_back (std::move (stored));
                      });
    return result;
}

void restoreWarpedClips (const std::vector<StoredWarpedClip>& clips)
{
    for (const auto& stored : clips)
    {
        auto& clip = *stored.clip;
        const auto start = beatsToTime (clip.edit, stored.clipStart);
        const auto beatsPerSecond = clip.edit.tempoSequence.getBeatsPerSecondAt (start);
        if (beatsPerSecond == stored.beatsPerSecond) // e.g. a time signature change
            continue;

        if (stored.loopLength > 0.0)
        {
            auto* undoManager = &clip.edit.getUndoManager();
            clip.state.setProperty (tracktion::IDs::loopStart, stored.loopStart / beatsPerSecond, undoManager);
            clip.state.setProperty (tracktion::IDs::loopLength, stored.loopLength / beatsPerSecond, undoManager);
        }
        clip.setPosition ({{start, beatsToTime (clip.edit, stored.clipEnd)}, seconds (stored.offset / beatsPerSecond)});
    }
}

//======================================================================================================================
WarpedAudioHold::WarpedAudioHold (tracktion::Edit& edit, const std::optional<std::set<juce::String>>& trackIds)
{
    const auto isMeant = [&trackIds] (tracktion::WaveAudioClip& clip)
    {
        const auto* const track = clip.getTrack();
        return !trackIds || (track != nullptr && trackIds->count (track->itemID.toString()) > 0);
    };
    std::vector<StretchRequest> requests;
    forEachAudioClip (edit,
                      [&] (tracktion::WaveAudioClip& clip)
                      {
                          if (auto request = isMeant (clip) ? stretchRequest (clip) : std::nullopt)
                              requests.push_back (std::move (*request));
                      });
    if (requests.empty())
        return;
    auto* cache = stretchedAudioCache (edit.engine);
    if (cache == nullptr)
    {
        problem = "This engine has no stretched audio cache";
        return;
    }
    user = std::make_unique<StretchedAudioCache::User> (*cache);
    user->setWanted (requests);
    const auto outcome = user->waitUntilReady();
    problem = outcome.error;
    if (outcome.secondsLeft)
    {
        pendingStretch = PendingStretch{{}, *outcome.secondsLeft};
        forEachAudioClip (edit,
                          [&] (tracktion::WaveAudioClip& clip)
                          {
                              if (const auto request = isMeant (clip) ? stretchRequest (clip) : std::nullopt;
                                  request && cache->status (*request).state != StretchStatus::State::ready)
                                  pendingStretch->clipIds.push_back (clip.itemID.toString().toStdString());
                          });
    }
}

WarpedAudioHold::~WarpedAudioHold() = default;

//======================================================================================================================
WarpSync::WarpSync (tracktion::Edit& editToFollow, StretchedAudioCache& cacheToUse)
    : StretchedAudioCache::User (cacheToUse)
    , edit (editToFollow)
    , cache (cacheToUse)
{
}

std::vector<juce::String> WarpSync::playedFiles()
{
    std::vector<juce::String> played;
    forEachAudioClip (edit,
                      [&] (tracktion::WaveAudioClip& clip)
                      {
                          if (!stretchRequest (clip))
                              return;
                          const auto playback = vibeWarpedPlayback (clip); // what the graph would play now
                          played.push_back (clip.itemID.toString() + "|" + playback.file.getFile().getFullPathName() +
                                            "|" + juce::String (playback.speedRatio, 12));
                      });
    return played;
}

void WarpSync::keepFilesOpen()
{
    std::map<juce::String, tracktion::AudioFileCache::Reader::Ptr> needed;
    forEachAudioClip (edit,
                      [&] (tracktion::WaveAudioClip& clip)
                      {
                          if (!isWarpedOrPitched (clip))
                              return;
                          const auto file = vibeWarpedPlayback (clip).file;
                          const auto path = file.getFile().getFullPathName();
                          if (needed.count (path) > 0)
                              return;
                          if (const auto open = openFiles.find (path); open != openFiles.end())
                          {
                              needed.insert (*open);
                              return;
                          }
                          // Compressed files are decoded into memory by another part of Tracktion.
                          if (file.isNull() || !file.getFile().existsAsFile() || file.getInfo().needsCachedProxy)
                              return;
                          auto reader = edit.engine.getAudioFileManager().cache.createReader (file);
                          if (reader == nullptr)
                              return;
                          // Maps the file now, in this thread (that is what a negative timeout means). Otherwise a
                          // background thread maps it some time after playback started and the first blocks are silent.
                          float leftMax = 0.0f, leftMin = 0.0f, rightMax = 0.0f, rightMin = 0.0f;
                          juce::ignoreUnused (reader->getRange (1, leftMax, leftMin, rightMax, rightMin, -1));
                          needed.emplace (path, std::move (reader));
                      });
    openFiles = std::move (needed);
}

std::map<std::string, WarpSync::ClipState> WarpSync::currentStates()
{
    std::map<std::string, ClipState> states;
    forEachAudioClip (edit,
                      [&] (tracktion::WaveAudioClip& clip)
                      {
                          const auto request = stretchRequest (clip);
                          if (!request)
                              return;
                          const auto position = clip.getPosition();
                          const auto loop = clip.getLoopRange();
                          states[clip.itemID.toString().toStdString()] = {
                              *request,
                              {position.getStart().inSeconds(), position.getEnd().inSeconds(),
                               position.getOffset().inSeconds(), loop.getStart().inSeconds(),
                               loop.getLength().inSeconds()},
                              cache.status (*request)};
                      });
    return states;
}

void WarpSync::noteStates()
{
    auto states = currentStates();
    for (const auto& [id, now] : states)
        if (const auto last = lastStates.find (id);
            last != lastStates.end() && last->second.request == now.request &&
            (last->second.status.state != now.status.state || last->second.status.error != now.status.error))
            stateChanged = true;
    lastStates = std::move (states);
}

void WarpSync::update()
{
    setWanted (stretchRequests (edit));
    forEachAudioClip (edit,
                      [&, states = currentStates()] (tracktion::WaveAudioClip& clip)
                      {
                          const auto id = clip.itemID.toString().toStdString();
                          const auto now = states.find (id);
                          const auto last = lastStates.find (id);
                          // A copy that failed for this clip before, not just now.
                          if (now != states.end() && last != lastStates.end() &&
                              now->second.status.state == StretchStatus::State::failed &&
                              last->second.status.state == StretchStatus::State::failed &&
                              last->second.place != now->second.place)
                              retryFailedStretch (clip);
                      });
    stretchedAudioChanged();
}

void WarpSync::stretchedAudioChanged()
{
    keepFilesOpen(); // before the graph is rebuilt
    // Tracktion rebuilds the graph itself when a clip changes, but not when another file becomes available.
    if (auto played = playedFiles(); played != lastPlayed)
    {
        lastPlayed = std::move (played);
        edit.restartPlayback();
    }
    noteStates();
}

bool WarpSync::lacksCopies() const noexcept
{
    return std::any_of (lastStates.begin(), lastStates.end(),
                        [] (const auto& item) { return item.second.status.state != StretchStatus::State::ready; });
}

bool WarpSync::shouldWaitBeforeRender (const std::optional<std::vector<std::string>>& trackIds, bool retryFailed)
{
    juce::Array<tracktion::Track*> rendered; // a listed group is rendered with everything in it (T-123)
    if (trackIds)
        for (const auto& id : *trackIds)
            if (auto* track = findTrack (edit, id))
                rendered.addArray (trackWithContents (*track));

    std::vector<StretchRequest> requests;
    forEachAudioClip (edit,
                      [&] (tracktion::WaveAudioClip& clip)
                      {
                          if (trackIds && !rendered.contains (clip.getTrack()))
                              return;
                          if (auto request = stretchRequest (clip))
                              requests.push_back (std::move (*request));
                      });
    if (retryFailed)
        for (const auto& request : requests)
            cache.retry (request);
    const auto seconds = cache.secondsUntilReady (requests);
    return seconds > 0.0 && seconds <= cache.waitLimitSeconds();
}

bool WarpSync::isStretching()
{
    for (const auto& request : stretchRequests (edit))
        if (!cache.find (request))
            return true;
    return false;
}
} // namespace vibe::model

//======================================================================================================================
// Called by Tracktion's graph builder (patched, cmake/Dependencies.cmake).
VibeWarpedPlayback vibeWarpedPlayback (tracktion::engine::AudioClipBase& clip)
{
    VibeWarpedPlayback playback{clip.getPlaybackFile(), clip.getSpeedRatio(), clip.getLoopRange()};
    auto* waveClip = dynamic_cast<tracktion::WaveAudioClip*> (&clip);
    if (waveClip == nullptr)
        return playback;
    const auto request = vibe::model::stretchRequest (*waveClip);
    if (!request)
        return playback;

    if (auto* cache = vibe::stretchedAudioCache (clip.edit.engine))
        if (const auto file = cache->find (*request))
        {
            playback.file = tracktion::AudioFile (clip.edit.engine, *file);
            return playback;
        }

    // Not ready yet: the file itself at the speed that keeps it on the beat, so the pitch is shifted meanwhile. The
    // loop starts at a file position, its length is song time (WaveNodeRealTime multiplies the length by the speed).
    const auto map = vibe::model::contentMap (*waveClip);
    const auto loopStart = playback.loopRange.getStart().inSeconds();
    const auto loopLength = playback.loopRange.getLength().inSeconds();
    if (request->map.empty())
        playback.speedRatio = 1.0 / request->timeRatio;
    else if (loopLength > 0.0)
        playback.speedRatio = (map.sourceAt (loopStart + loopLength) - map.sourceAt (loopStart)) / loopLength;
    else
    {
        // T-134: one speed cannot follow the markers. This one is right in the middle of the clip.
        const auto position = clip.getPosition();
        const auto middle = position.getOffset().inSeconds() + position.getLength().inSeconds() / 2.0;
        playback.speedRatio = map.sourceAt (middle) / middle;
    }
    if (!(playback.speedRatio > 0.0) || !std::isfinite (playback.speedRatio))
        playback.speedRatio = 1.0;
    if (loopLength > 0.0)
        playback.loopRange = {tracktion::TimePosition::fromSeconds (std::max (0.0, map.sourceAt (loopStart))),
                              playback.loopRange.getLength()};
    return playback;
}
