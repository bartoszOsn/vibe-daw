#include "vibe/model/WarpMarkers.h"

#include "vibe/EngineHost.h"
#include "vibe/model/AudioClipEdits.h"
#include "vibe/model/ClipWarp.h"
#include "vibe/model/Clips.h"
#include "vibe/model/StretchedAudio.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <utility>

namespace vibe::model
{
namespace
{
const juce::Identifier& markersProperty()
{
    static const juce::Identifier property{"vibeWarpMarkers"};
    return property;
}

constexpr int bytesPerMarker = 2 * static_cast<int> (sizeof (double));

juce::MemoryBlock toBinary (const std::vector<WarpMarker>& markers)
{
    juce::MemoryOutputStream stream;
    for (const auto& marker : markers)
    {
        stream.writeDouble (marker.sourceTime); // little endian on every system
        stream.writeDouble (marker.beat);
    }
    return stream.getMemoryBlock();
}

audio::TimeMap calculatedMap (tracktion::WaveAudioClip& clip, const std::vector<WarpMarker>& markers)
{
    const auto beatsPerSecond = beatsPerSecondAt (clip);
    std::vector<audio::TimeMapPoint> points;
    points.reserve (markers.size());
    for (const auto& marker : markers)
        points.push_back ({marker.sourceTime, marker.beat / beatsPerSecond});
    return audio::TimeMap (contentStretch (clip), std::move (points));
}
} // namespace

std::vector<WarpMarker> warpMarkers (const tracktion::Clip& clip)
{
    const auto* const data = clip.state.getProperty (markersProperty()).getBinaryData();
    if (data == nullptr || !warpSourceBpm (clip))
        return {};
    std::vector<WarpMarker> markers;
    markers.reserve (data->getSize() / bytesPerMarker);
    juce::MemoryInputStream stream (*data, false);
    while (stream.getNumBytesRemaining() >= bytesPerMarker)
    {
        WarpMarker marker;
        marker.sourceTime = stream.readDouble();
        marker.beat = stream.readDouble();
        // Only a damaged project file has other values.
        if (!std::isfinite (marker.sourceTime) || !std::isfinite (marker.beat) || marker.sourceTime < 0.0 ||
            (!markers.empty() && !(marker.sourceTime > markers.back().sourceTime && marker.beat > markers.back().beat)))
            return {};
        markers.push_back (marker);
    }
    return markers;
}

std::string warpMarkersHash (const std::vector<WarpMarker>& markers)
{
    // FNV-1a 64-bit, as Clip.notesHash.
    std::uint64_t hash = 14695981039346656037u;
    const auto data = toBinary (markers);
    for (const auto byte : data)
        hash = (hash ^ static_cast<std::uint8_t> (byte)) * 1099511628211u;
    char text[17];
    std::snprintf (text, sizeof (text), "%016llx", static_cast<unsigned long long> (hash));
    return text;
}

audio::TimeMap beatMap (double sourceBpm, const std::vector<WarpMarker>& markers)
{
    std::vector<audio::TimeMapPoint> points;
    points.reserve (markers.size());
    for (const auto& marker : markers)
        points.push_back ({marker.sourceTime, marker.beat});
    return audio::TimeMap (sourceBpm / 60.0, std::move (points));
}

audio::TimeMap contentMap (tracktion::WaveAudioClip& clip)
{
    if (const auto content = warpContent (clip))
        return content->map;
    return calculatedMap (clip, warpMarkers (clip));
}

std::shared_ptr<const WarpContent> WarpContentCache::find (tracktion::WaveAudioClip& clip)
{
    JUCE_ASSERT_MESSAGE_THREAD
    const auto* const stored = clip.state.getProperty (markersProperty()).getBinaryData();
    const auto sourceBpm = stored == nullptr ? std::nullopt : warpSourceBpm (clip);
    if (!sourceBpm)
        return nullptr;
    const auto length = clip.getAudioFile().getLength();
    if (!(length > 0.0))
        return nullptr;
    const auto beatsPerSecond = beatsPerSecondAt (clip);
    const auto known = std::find_if (entries.begin(), entries.end(),
                                     [&] (const Entry& entry)
                                     {
                                         return juce::exactlyEqual (entry.sourceBpm, *sourceBpm) &&
                                                juce::exactlyEqual (entry.beatsPerSecond, beatsPerSecond) &&
                                                juce::exactlyEqual (entry.fileLength, length) &&
                                                entry.stored == *stored;
                                     });
    if (known != entries.end())
    {
        entries.splice (entries.begin(), entries, known);
        return known->content;
    }

    auto content = std::make_shared<WarpContent>();
    content->markers = warpMarkers (clip);
    if (content->markers.empty())
        return nullptr;
    ++calculated;
    content->markersHash = warpMarkersHash (content->markers);
    content->map = calculatedMap (clip, content->markers);
    content->timeRatio = contentStretch (clip);
    // Markers that change nothing need no copy of their own. 1 microsecond is a small part of a sample.
    constexpr double tolerance = 1.0e-6;
    auto points = content->map.simplified (length, tolerance);
    if (points.size() > 2 || std::abs (points.front().target) > tolerance)
        content->stretchMap = std::make_shared<const StretchMap> (std::move (points));
    else if (std::abs (points.back().target - length * content->timeRatio) > tolerance)
        content->timeRatio = points.back().target / length;

    entries.push_front ({*stored, *sourceBpm, beatsPerSecond, length, std::move (content)});
    if (entries.size() > maxEntries)
        entries.pop_back();
    return entries.front().content;
}

std::shared_ptr<const WarpContent> warpContent (tracktion::WaveAudioClip& clip)
{
    if (auto* const cache = stretchedAudioCache (clip.edit.engine))
        return cache->warpContents().find (clip);
    return WarpContentCache().find (clip);
}

void setWarpWithMarkers (tracktion::WaveAudioClip& clip, std::optional<double> sourceBpm,
                         const std::vector<WarpMarker>& markers, const ContentChange& change)
{
    auto* const undoManager = &clip.edit.getUndoManager();
    setWarpSourceBpm (clip, sourceBpm);
    if (markers.empty() || !sourceBpm)
        clip.state.removeProperty (markersProperty(), undoManager);
    else
        clip.state.setProperty (markersProperty(), toBinary (markers), undoManager);

    const auto beatsPerSecond = beatsPerSecondAt (clip);
    if (change.loopStart)
        clip.state.setProperty (tracktion::IDs::loopStart, *change.loopStart / beatsPerSecond, undoManager);
    if (change.loopLength)
        clip.state.setProperty (tracktion::IDs::loopLength, *change.loopLength / beatsPerSecond, undoManager);
    if (!change.offset && !change.length)
        return;
    auto position = clip.getPosition();
    if (change.offset)
        position.offset = tracktion::TimeDuration::fromSeconds (*change.offset / beatsPerSecond);
    if (change.length)
        position.time = position.time.withEnd (beatsToTime (clip.edit, clipSpan (clip).start + *change.length));
    clip.setPosition (position);
}
} // namespace vibe::model
