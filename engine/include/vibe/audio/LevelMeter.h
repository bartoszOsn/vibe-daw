#pragma once

#include <tracktion_engine/tracktion_engine.h>
#include <tracktion_graph/tracktion_graph.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>

namespace vibe::audio
{
/** Linear levels of one meter (T-050): index 0 = left, 1 = right. 0 means silence (-inf dBFS). */
struct LevelReading
{
    std::array<float, 2> peak{};
    std::array<float, 2> rms{};
};

/**
    A stereo peak/RMS level meter (T-050), written by the audio thread and read by any thread.

    Ballistics (applied on the audio thread, once per processed block):
    - peak: the highest absolute sample value, held and falling at peakFallDbPerSecond;
    - rms: exponentially averaged mean square with time constant rmsTimeConstantSeconds (equivalent to a ~300 ms
      averaging window; falls at ~29 dB/s, so it stays below the peak), reported as its root.
    Levels below silenceThreshold (-150 dBFS) snap to 0, so a decaying meter reaches exact silence (and never
    produces denormals).
    A mono block feeds both channels; channels beyond the first two are ignored.

    When no block has been processed for staleAfterMilliseconds (a muted track's devices are not processed, the
    device stopped, an Edit without playback) the meter reads silence, and the next block starts from silence
    instead of continuing the old ballistics.

    Threading: process() runs on the audio thread and does not allocate, lock, log or do I/O; it only reads a
    monotonic millisecond clock (juce::Time::getMillisecondCounter()) and stores atomics. read() and reset() may run
    on any thread. Every value is its own lock-free atomic, so a reader can see the channels of two consecutive
    blocks mixed (harmless for a meter). Meant for one writer; concurrent writers do not break anything but may lose
    one block's update.
*/
class LevelMeter final
{
public:
    static constexpr double peakFallDbPerSecond = 24.0;
    static constexpr double rmsTimeConstantSeconds = 0.15;
    static constexpr float silenceThreshold = 3.1623e-8f; // -150 dBFS
    static constexpr std::uint32_t staleAfterMilliseconds = 250;

    LevelMeter() = default;
    LevelMeter (const LevelMeter&) = delete;
    LevelMeter& operator= (const LevelMeter&) = delete;

    /** Audio thread. `left`/`right` point at numSamples samples each; pass the same pointer twice for mono and
        nullptr for no audio (counts as a silent block). */
    void process (const float* left, const float* right, int numSamples, double sampleRate) noexcept;

    /** Feeds channels 0 and 1 of a buffer (channel 0 twice if mono). Audio thread. */
    void process (const juce::AudioBuffer<float>& buffer, int startSample, int numSamples, double sampleRate) noexcept;

    /** The current levels; silence if nothing was processed for staleAfterMilliseconds. Any thread. */
    [[nodiscard]] LevelReading read() const noexcept;

    /** Back to silence. Any thread (a concurrent process() may survive it). */
    void reset() noexcept;

private:
    [[nodiscard]] static std::uint32_t nowMilliseconds() noexcept;

    std::array<std::atomic<float>, 2> peak{};
    std::array<std::atomic<float>, 2> meanSquare{};
    std::atomic<std::uint32_t> lastUpdateMilliseconds{0};
    std::atomic<bool> hasLevels{false};

    static_assert (std::atomic<float>::is_always_lock_free);
    static_assert (std::atomic<std::uint32_t>::is_always_lock_free);
    static_assert (std::atomic<bool>::is_always_lock_free);
};

/** Converts a linear level to dBFS, with silence (and anything below it) as meterFloorDb. */
inline constexpr float meterFloorDb = -160.0f;
[[nodiscard]] float levelToMeterDb (float level) noexcept;

/**
    A graph node that passes its input through unchanged and feeds it to `meter` (T-050, master output meter).
    Installed by vibe::EngineHost as Tracktion's EditNodeBuilder::insertOptionalLastStageNode, so it sits after the
    master plugins, master volume and master fades of every output device of a live playback graph (offline renders
    do not use it).
*/
[[nodiscard]] std::unique_ptr<tracktion::graph::Node> makeLevelMeterNode (std::unique_ptr<tracktion::graph::Node> input,
                                                                          std::shared_ptr<LevelMeter> meter);
} // namespace vibe::audio
