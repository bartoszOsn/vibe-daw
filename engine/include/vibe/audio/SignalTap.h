#pragma once

#include <tracktion_engine/tracktion_engine.h>
#include <tracktion_graph/tracktion_graph.h>

#include <array>
#include <atomic>
#include <cstddef>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <vector>

namespace vibe::audio
{
/**
    Copies the stereo signal at one place of the playback graph to the message thread (T-127), through a lock-free FIFO:
    the signal behind a device and, for a device tap, also the signal in front of it, sample by sample in step.

    While nobody listens (isActive() false, the default) a call only reads one atomic, and there is no buffer. If the
    reader falls behind by more than capacityFrames, new samples are dropped until it has read; only their peak is kept
    (takeDroppedPeaks()).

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

    struct Peaks
    {
        float output = 0.0f;
        float input = 0.0f;
    };
    /** The highest absolute samples among those dropped since the last call or start(); 0 if none were. Message thread.
     */
    [[nodiscard]] Peaks takeDroppedPeaks() noexcept;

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
    /** Notes the peak of the samples of this block that have no place in the FIFO. */
    void noteDropped (std::atomic<float>& peak, const float* left, const float* right, int numSamples) const noexcept;

    const Signals signals;
    juce::AbstractFifo fifo{capacityFrames};
    std::array<std::vector<float>, numChannels> buffers; ///< written by the audio thread, read inside FIFO regions only
    std::atomic<bool> active{false};
    std::atomic<double> rate{0.0};
    std::atomic<float> droppedOutputPeak{0.0f};
    std::atomic<float> droppedInputPeak{0.0f};

    // Audio thread only.
    Region region;
    bool inputCaptured = false;

    static_assert (std::atomic<double>::is_always_lock_free);
    static_assert (std::atomic<float>::is_always_lock_free);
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

    /** Drops the taps of deleted devices: those that nothing else holds (no playback graph, no watch; Tracktion keeps a
       replaced graph until it replaces the next one) and whose id is not among the ones `existing` returns, which is
       only called if there is a candidate. */
    void dropUnused (const tracktion::Edit& edit, const std::function<std::set<tracktion::EditItemID>()>& existing);

private:
    std::map<const tracktion::Edit*, std::map<tracktion::EditItemID, std::shared_ptr<SignalTap>>> edits;
};

/** Hand a block of a graph node to the tap: what the node gets, and then what it puts out. Tracktion's node of every
    device calls them in live playback graphs (patched, cmake/Dependencies.cmake), so an unwatched device costs two
    atomic reads per block and no graph node. Audio thread. */
void captureTapInput (SignalTap& tap, choc::buffer::ChannelArrayView<float> audio) noexcept;
void captureTapOutput (SignalTap& tap, choc::buffer::ChannelArrayView<float> audio, double sampleRate) noexcept;

/** A graph node that passes audio and MIDI through unchanged and captures the audio as the tap's output and, if it has
    one, input: for the master, and for a device without a node. Returns `input` if there is no tap. */
[[nodiscard]] std::unique_ptr<tracktion::graph::Node> makeSignalTapNode (std::unique_ptr<tracktion::graph::Node> input,
                                                                         std::shared_ptr<SignalTap> tap);
} // namespace vibe::audio
