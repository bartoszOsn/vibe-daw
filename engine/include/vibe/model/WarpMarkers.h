#pragma once

#include "vibe/audio/TimeMap.h"

#include <tracktion_engine/tracktion_engine.h>

#include <cstddef>
#include <list>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace vibe::model
{
/**
    Warp markers (T-134, docs/decisions/T-134.md): each pins a moment of a warped clip's file to a beat. The audio
    between two markers is stretched evenly; before the first and after the last one the file plays at its sourceBpm.

    Beats count the clip's content, as its offset and loop do: the marker's place in the song is clip start - offset +
    beat. So markers stay right when the clip is moved, trimmed, split or copied, and when the project tempo changes.
    Without markers beat 0 is the start of the file. With them the file can begin later (silence before it) or earlier:
    what comes before beat 0 cannot be played.

    Stored in the clip's state as `vibeWarpMarkers`: pairs of 64-bit floats, little endian. Message thread only.
*/
struct WarpMarker
{
    double sourceTime = 0.0; ///< seconds from the start of the file
    double beat = 0.0;
    bool operator== (const WarpMarker&) const = default;
};

inline constexpr int maxWarpMarkers = 10000;
/** Times closer than this mean the same marker. */
inline constexpr double sameMarkerSeconds = 0.0005;
/** Range of the tempo that the audio between two markers may get in its file. */
inline constexpr double minMarkerBpm = 5.0;
inline constexpr double maxMarkerBpm = 5000.0;

/** In order; empty for a clip that is not warped. */
[[nodiscard]] std::vector<WarpMarker> warpMarkers (const tracktion::Clip& clip);

/** Changes whenever a marker does. */
[[nodiscard]] std::string warpMarkersHash (const std::vector<WarpMarker>& markers);

/** From seconds of the file to beats of the content. */
[[nodiscard]] audio::TimeMap beatMap (double sourceBpm, const std::vector<WarpMarker>& markers);

/** From seconds of the clip's file to seconds of its content, at the current tempo. For clips without warp, too. */
[[nodiscard]] audio::TimeMap contentMap (tracktion::WaveAudioClip& clip);

struct StretchMap;

/** What follows from a clip's markers, its source tempo, the project tempo and the length of its file. */
struct WarpContent
{
    std::vector<WarpMarker> markers;
    std::string markersHash; ///< warpMarkersHash()
    audio::TimeMap map;      ///< contentMap()
    /** The copy the clip needs: one ratio, or a map if that is not enough. */
    double timeRatio = 1.0;
    std::shared_ptr<const StretchMap> stretchMap;
};

/** Remembers WarpContents: they are needed several times after every command, for every clip, and a clip can have
    thousands of markers. Clips with the same markers (the parts of a split clip, copies) share one. Owned by the
    StretchedAudioCache. Message thread only. */
class WarpContentCache final
{
public:
    /** Of a clip with markers whose file can be read; nullptr for others. */
    [[nodiscard]] std::shared_ptr<const WarpContent> find (tracktion::WaveAudioClip& clip);

    /** Number of contents calculated so far (for tests). */
    [[nodiscard]] int calculatedCount() const noexcept { return calculated; }

private:
    struct Entry
    {
        juce::MemoryBlock stored; ///< the markers as they are stored in the clip
        double sourceBpm = 0.0, beatsPerSecond = 0.0, fileLength = 0.0;
        std::shared_ptr<const WarpContent> content;
    };
    static constexpr std::size_t maxEntries = 256;
    std::list<Entry> entries; ///< the most recently used first
    int calculated = 0;
};

/** The clip's content from its engine's cache; nullptr for a clip without markers or whose file cannot be read. */
[[nodiscard]] std::shared_ptr<const WarpContent> warpContent (tracktion::WaveAudioClip& clip);

/** New values of a clip in beats; those that are not set stay. */
struct ContentChange
{
    std::optional<double> offset; ///< for a looped clip: from the loop start
    std::optional<double> length;
    std::optional<double> loopStart, loopLength;
};

/** Sets the warp and the markers (none without a sourceBpm) and applies `change`. */
void setWarpWithMarkers (tracktion::WaveAudioClip& clip, std::optional<double> sourceBpm,
                         const std::vector<WarpMarker>& markers, const ContentChange& change);
} // namespace vibe::model
