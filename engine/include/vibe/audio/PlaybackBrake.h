#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <utility>

namespace vibe::audio
{
/**
    T-207: stops the play head when a stop is asked for and the message thread is too busy to run it (docs/decisions/
    T-207.md).

    Commands run on the message thread, so a transport.stop waits for the command that runs there: a batch, or a single
    operation that cannot be interrupted (loading a plug-in). The thread that receives the stop (network or MIDI) takes
    a Token instead of waiting. If the token still exists after delayMilliseconds, the audio thread stops the play head
    at the start of its next block. The command itself then runs when its turn comes: it finds the play head where it
    stopped, and brings Tracktion's transport, the play head's position and the clients up to date.

    A stop that is served in time never gets here, so the brake changes nothing in the normal case.

    One per engine, for all its playback contexts (a version switch replaces the Edit while a stop waits).

    It stops a recording too (T-213): the take ends where the play head stopped. It becomes clips, as one undo
    step of its own, when the stop itself runs; clients see the recording as active until then. Until then Tracktion
   must not end the take on its own, which would be inside whatever command runs: a patch in cmake/Dependencies.cmake
   asks isPlayHeadBraked().
*/
class PlaybackBrake final
{
public:
    /** Below the 100 ms a stop may take, with room for an audio block; above what a stop normally waits. */
    static constexpr std::uint32_t delayMilliseconds = 40;
    /** Longer than the largest audio block. */
    static constexpr std::uint32_t playingExpiresMilliseconds = 500;

    /** A stop that has not run yet. Give it up (destroy it) when it has. */
    class Token final
    {
    public:
        Token() = default;
        explicit Token (std::shared_ptr<PlaybackBrake> brakeToHold);
        ~Token() { release(); }
        Token (Token&& other) noexcept
            : brake (std::move (other.brake))
        {
        }
        Token& operator= (Token&& other) noexcept
        {
            if (this != &other)
            {
                release();
                brake = std::move (other.brake);
            }
            return *this;
        }
        Token (const Token&) = delete;
        Token& operator= (const Token&) = delete;

        [[nodiscard]] explicit operator bool() const noexcept { return brake != nullptr; }
        void release() noexcept;

    private:
        std::shared_ptr<PlaybackBrake> brake;
    };

    /** Audio thread, at the start of each block of a live playback context: whether to stop its play head. */
    [[nodiscard]] bool shouldStop (bool playHeadRuns) noexcept;

    /** True while the brake holds the play head. Any thread. */
    [[nodiscard]] bool isEngaged() const noexcept;

    /** Whether the play head ran in the last audio block. Any thread. False if that was a while ago: blocks end without
        a last word when their project is closed. */
    [[nodiscard]] bool isPlaying() const noexcept;

    /** The playback context with the running play head is gone. Message thread. */
    void playbackEnded() noexcept { playing.store (false); }

    /** Playback that the user starts now is not meant by the stops that wait already. Message thread. */
    void playbackRequested() noexcept { answered.store (latest.load()); }

private:
    std::atomic<int> waiting{0};
    std::atomic<std::uint32_t> latest{0};   ///< number of the latest token
    std::atomic<std::uint32_t> answered{0}; ///< tokens up to this one no longer count
    std::atomic<std::uint32_t> since{0};    ///< juce::Time::getMillisecondCounter() of the oldest waiting token
    std::atomic<bool> playing{false};
    std::atomic<std::uint32_t> lastBlock{0}; ///< time of the last shouldStop()

    static_assert (std::atomic<int>::is_always_lock_free);
    static_assert (std::atomic<std::uint32_t>::is_always_lock_free);
    static_assert (std::atomic<bool>::is_always_lock_free);
};
} // namespace vibe::audio
