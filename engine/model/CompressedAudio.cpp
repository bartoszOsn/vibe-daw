#include "vibe/model/CompressedAudio.h"

#include "vibe/model/Tracks.h"

#include <algorithm>
#include <array>
#include <thread>

#include "tracktion_WarpedPlayback.h" // cmake/patches

namespace vibe::model
{
namespace
{
constexpr auto playedSoon = tracktion::TimeDuration::fromSeconds (0.5);

/** The last sample of the played file that `clip` needs to play from `position` for `playedSoon`; for a looped clip all
    of the loop. Not limited to the file. */
tracktion::SampleCount lastSampleNeeded (tracktion::WaveAudioClip& clip, const VibeWarpedPlayback& playback,
                                         tracktion::TimePosition position, double fileSampleRate)
{
    if (clip.isLooping())
    {
        const auto& loop = playback.loopRange; // starts in file seconds, its length is song time
        return tracktion::toSamples (loop.getStart() + loop.getLength() * playback.speedRatio, fileSampleRate) - 1;
    }
    const auto range = clip.getPosition();
    const auto end = std::min (std::max (position, range.getStart()) + playedSoon, range.getEnd());
    const auto intoFile = (end - range.getStart() + range.getOffset()) * playback.speedRatio;
    return tracktion::toSamples (tracktion::toPosition (intoFile), fileSampleRate);
}

/** Tracktion decompresses in order, so every sample before this one is there too. (Not getProportionComplete(): it
    crashes once the file is complete.) */
bool isDecompressed (tracktion::BufferedAudioReader& reader, tracktion::SampleCount sample)
{
    float value = 0.0f;
    const std::array<int*, 1> destination{reinterpret_cast<int*> (&value)};
    return reader.readSamples (destination.data(), 1, 0, sample, 1);
}
} // namespace

bool waitForCompressedAudio (tracktion::Edit& edit, tracktion::TimePosition position, std::chrono::milliseconds maxWait)
{
    JUCE_ASSERT_MESSAGE_THREAD
    const auto deadline = std::chrono::steady_clock::now() + maxWait;
    for (auto* track : arrangementTracks (edit))
        for (auto* item : track->getClips())
        {
            auto* clip = dynamic_cast<tracktion::WaveAudioClip*> (item);
            if (clip == nullptr || clip->getPosition().getEnd() <= position ||
                clip->getPosition().getStart() >= position + playedSoon)
                continue;
            // The file that the graph plays: for a warped clip its stretched copy (a WAV file), once that is ready.
            const auto playback = vibeWarpedPlayback (*clip);
            const auto& file = playback.file;
            if (file.isNull() || !file.getInfo().needsCachedProxy)
                continue;
            const auto reader = edit.engine.getBufferedAudioFileManager().get (file.getFile());
            if (reader == nullptr || reader->lengthInSamples <= 0)
                continue;
            const auto needed = std::clamp<tracktion::SampleCount> (
                lastSampleNeeded (*clip, playback, position, reader->sampleRate), 0, reader->lengthInSamples - 1);
            while (!isDecompressed (*reader, needed))
            {
                if (std::chrono::steady_clock::now() >= deadline)
                    return false;
                std::this_thread::sleep_for (std::chrono::milliseconds (1));
            }
        }
    return true;
}
} // namespace vibe::model
