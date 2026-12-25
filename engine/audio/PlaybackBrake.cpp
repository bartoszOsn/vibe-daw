#include "vibe/audio/PlaybackBrake.h"

#include <juce_core/juce_core.h>

namespace vibe::audio
{
PlaybackBrake::Token::Token (std::shared_ptr<PlaybackBrake> brakeToHold)
    : brake (std::move (brakeToHold))
{
    if (brake == nullptr)
        return;
    // Two threads (network, MIDI) may do this at once; the worst case is a `since` that is a moment off.
    if (brake->waiting.load() == 0 || brake->answered.load() == brake->latest.load())
        brake->since.store (juce::Time::getMillisecondCounter());
    ++brake->latest;
    ++brake->waiting;
}

void PlaybackBrake::Token::release() noexcept
{
    if (brake != nullptr)
        --brake->waiting;
    brake.reset();
}

bool PlaybackBrake::isEngaged() const noexcept
{
    return waiting.load() > 0 && latest.load() != answered.load() && !recording.load() &&
           juce::Time::getMillisecondCounter() - since.load() >= delayMilliseconds;
}

bool PlaybackBrake::shouldStop (bool playHeadRuns) noexcept
{
    const bool stop = playHeadRuns && isEngaged();
    lastBlock.store (juce::Time::getMillisecondCounter(), std::memory_order_relaxed);
    playing.store (playHeadRuns && !stop);
    return stop;
}

bool PlaybackBrake::isPlaying() const noexcept
{
    return playing.load() && juce::Time::getMillisecondCounter() - lastBlock.load() < playingExpiresMilliseconds;
}
} // namespace vibe::audio
