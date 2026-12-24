#pragma once

#include <tracktion_engine/tracktion_engine.h>
#include <tracktion_graph/tracktion_graph.h>

#include <array>
#include <atomic>
#include <cstddef>
#include <map>
#include <memory>
#include <vector>

namespace vibe::audio
{
/**
    Copies the stereo signal at one place of the playback graph to the message thread (T-127), through a lock-free FIFO:
    the signal behind a device and, for a device tap, also the signal in front of it, sample by sample in step.

    While nobody listens (isActive() false, the default) the audio thread only reads one atomic per call, and there is
   no buffer. If the reader falls behind by more than capacityFrames, new samples are dropped until it has read.

    Threading: one writer (the audio thread) and one reader (the message thread). captureInput() and captureOutput() do
    not allocate, lock, log or do I/O. The buffers are allocated by the first start() and stay until the tap goes: the
    audio thread may still be writing to them right after stop().
*/
class SignalTap final
{
public:
    enum class Signals
    {
        output,        ///< captureOutput() only
        inputAndOutput ///< captureInput(), then captureOutput(), in every block
    };

    /** 0.7 s at 48 kHz. */
    static constexpr int capacityFrames = 1 << 15;
    static constexpr std::size_t numChannels = 4;

    enum Channel : std::size_t
    {
        outputLeft,
        outputRight,
        inputLeft,
        inputRight
    };

    explicit SignalTap (Signals signalsToCapture) noexcept
        : signals (signalsToCapture)
    {
    }
    SignalTap (const SignalTap&) = delete;
    SignalTap& operator= (const SignalTap&) = delete;

    /** Audio thread. Each pointer holds numSamples samples; pass the same one twice for mono and nullptr for silence.
     */
    void captureInput (const float* left, const float* right, int numSamples) noexcept;
    void captureOutput (const float* left, const float* right, int numSamples, double sampleRate) noexcept;

    /** Starts or stops capturing. start() forgets samples that were not read. Message thread. */
    void start();
    void stop() noexcept;
    [[nodiscard]] bool isActive() const noexcept { return active.load (std::memory_order_relaxed); }
    [[nodiscard]] bool hasInput() const noexcept { return signals == Signals::inputAndOutput; }

    /** Appends everything captured since the last call to `destination` (Channel order; the input channels are only
        touched if hasInput()) and returns the number of frames. Message thread. */
    int read (std::array<std::vector<float>, numChannels>& destination);

    /** Sample rate of the last captured block; 0 before the first one. Any thread. */
    [[nodiscard]] double sampleRate() const noexcept { return rate.load (std::memory_order_relaxed); }

private:
    /** Where the current block goes in the FIFO: up to two parts (it wraps around). */
    struct Region
    {
        int start1 = 0;
        int size1 = 0;
        int start2 = 0;
        int size2 = 0;
    };

    void write (Channel channel, const float* source) noexcept;

    const Signals signals;
    juce::AbstractFifo fifo{capacityFrames};
    std::array<std::vector<float>, numChannels> buffers; ///< written by the audio thread, read inside FIFO regions only
    std::atomic<bool> active{false};
    std::atomic<double> rate{0.0};

    // Audio thread only.
    Region region;
    bool inputCaptured = false;

    static_assert (std::atomic<double>::is_always_lock_free);
};

/** The taps of the devices of an engine's open projects (T-127), by device id, so that a tap outlives the playback
   graph (which is rebuilt while a client watches). An Edit takes part between add() and remove() (model::LiveWatches);
   other Edits (temporary ones) have none. Message thread. */
class DeviceTaps final
{
public:
    void add (const tracktion::Edit& edit);
    void remove (const tracktion::Edit& edit);

    /** The device's tap, created on first use; nullptr for an Edit that takes no part. */
    [[nodiscard]] std::shared_ptr<SignalTap> tapFor (const tracktion::Edit& edit, tracktion::EditItemID deviceId);

private:
    std::map<const tracktion::Edit*, std::map<tracktion::EditItemID, std::shared_ptr<SignalTap>>> edits;
};

/** A graph node that passes audio and MIDI through unchanged and captures the audio as the tap's input or output.
    Returns `input` if there is no tap. */
enum class TapSide
{
    input,
    output
};
[[nodiscard]] std::unique_ptr<tracktion::graph::Node> makeSignalTapNode (std::unique_ptr<tracktion::graph::Node> input,
                                                                         std::shared_ptr<SignalTap> tap, TapSide side);
} // namespace vibe::audio
