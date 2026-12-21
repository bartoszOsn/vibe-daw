#pragma once

#include <juce_audio_basics/juce_audio_basics.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>

namespace vibe::audio
{
/** Number of input channels of the test audio device (T-069). */
inline constexpr int testInputChannels = 2;

/**
    The stream clock of a real-time device (T-069): which stream sample the device's current block starts at, and
    the wall-clock time (juce::Time::getMillisecondCounterHiRes(), the clock Tracktion stamps MIDI input with) at
    which the device called its callback for that block.

    Stream samples count from 0 at the moment a callback is attached to the device (juce::AudioIODevice::start).
    Tracktion's global stream time restarts at the same moment, but it does not advance during blocks Tracktion skips
    (DeviceManager suspended while device lists are rebuilt, CPU-overload muting), so it lags behind the device's
    stream by tracktionOffset() samples: Tracktion's stream time of device stream sample n is
    (n - tracktionOffset()) / sampleRate. The test devices measure the offset every block (TestDevices).

    The audio thread publishes one snapshot per block with a sequence lock made of atomics (lock-free, wait-free for
    the writer); any other thread reads a consistent snapshot with read().
*/
class DeviceStreamClock final
{
public:
    struct Snapshot
    {
        /** Stream sample at which the current (latest) block starts. */
        std::int64_t blockStartSample = 0;
        /** Wall-clock time in milliseconds (juce::Time::getMillisecondCounterHiRes) at the block's callback. */
        double blockStartWallMs = 0.0;
        double sampleRate = 0.0;
        /** Length of that block in samples. */
        int blockSamples = 0;
        /** Which stream this is: counts start() calls (T-070), so stream samples of different streams (each starts
            at 0) are never mixed up. */
        std::uint64_t epoch = 0;
    };

    /** The stream's epoch (see Snapshot::epoch; the latest stream's, also while stopped) and whether it is running
        (started, maybe without a published block yet). Any thread except the audio thread that publishes. */
    struct State
    {
        std::uint64_t epoch = 0;
        bool running = false;
    };
    [[nodiscard]] State state() const noexcept;

    /** The latest snapshot, or nothing if the device is not streaming to a callback. Any thread except the audio
        thread that publishes. */
    [[nodiscard]] std::optional<Snapshot> read() const noexcept;

    /** Audio thread (or the control thread while no callback runs): the stream (re)starts at sample 0. */
    void start (double sampleRate) noexcept;
    /** Audio thread: the block of `numSamples` samples starting at `blockStartSample` is about to be passed to the
        callback (called at wall time `wallMs`). */
    void publish (std::int64_t blockStartSample, int numSamples, double wallMs) noexcept;
    /** Control thread: the stream stopped (no callback attached any more). */
    void stop() noexcept;

    /** Device stream samples minus Tracktion stream samples at the latest block (0 until measured). Any thread. */
    [[nodiscard]] std::int64_t tracktionOffset() const noexcept { return trackOffset.load (std::memory_order_relaxed); }
    /** Audio thread: records the offset measured after Tracktion processed a block. */
    void setTracktionOffset (std::int64_t offset) noexcept { trackOffset.store (offset, std::memory_order_relaxed); }

    /** Stream sample of the latest block that Tracktion has completely handled (its callback returned), -1 before
        the first one after start(). While it equals read()->blockStartSample, Tracktion is not inside a block
        callback, so its per-block state (MIDI inputs' adjustSecs, tracktionOffset()) is stable until the next block
        starts. Any thread. */
    [[nodiscard]] std::int64_t processedBlockStart() const noexcept
    {
        return processed.load (std::memory_order_acquire);
    }
    /** Audio thread, after Tracktion's callback for the block starting at `blockStartSample` returned. */
    void markProcessed (std::int64_t blockStartSample) noexcept
    {
        processed.store (blockStartSample, std::memory_order_release);
    }

private:
    std::atomic<std::uint64_t> sequence{0};
    std::atomic<std::int64_t> startSample{0};
    std::atomic<double> wallMs{0.0};
    std::atomic<double> rate{0.0};
    std::atomic<int> blockLength{0};
    std::atomic<bool> running{false};
    std::atomic<bool> published{false};
    std::atomic<std::int64_t> trackOffset{0};
    std::atomic<std::int64_t> processed{-1};
    std::atomic<std::uint64_t> epochCount{0};
};

/**
    The signal of the test audio device's inputs (T-069): a WAV (or AIFF/FLAC) file read completely into memory
    when the engine starts, so the audio thread only copies samples (no I/O, no allocation).

    The input plays the file in a loop from stream sample 0: input sample at stream sample n is file sample
    n mod length. Samples are delivered unchanged (no resampling, no gain, no dither): a file whose sample rate
    differs from the device's simply plays at the device rate. A mono file feeds both input channels, a stereo file
    one channel each; channels beyond the second are ignored. Without a file (silent()) the inputs are silent.
*/
class TestAudioInput final
{
public:
    /** Reads `file` completely. Returns nullptr and sets `error` if it cannot be read, is empty or is longer than
        maxLengthSamples. */
    [[nodiscard]] static std::shared_ptr<const TestAudioInput> load (const juce::File& file, std::string& error);
    /** Inputs that deliver silence. */
    [[nodiscard]] static std::shared_ptr<const TestAudioInput> silent();

    /** Longest accepted file: 10 minutes at 192 kHz. */
    static constexpr std::int64_t maxLengthSamples = std::int64_t{10} * 60 * 192000;

    /** Audio thread: writes the input samples of stream samples [streamSample, streamSample + numSamples) into
        `destination` (testInputChannels channels; null channel pointers are skipped). No allocation, locks or I/O. */
    void read (std::int64_t streamSample, float* const* destination, int numChannels, int numSamples) const noexcept;

    /** The file, or an empty juce::File for silent(). */
    [[nodiscard]] const juce::File& file() const noexcept { return sourceFile; }
    /** Channels in the file (0 for silent()). */
    [[nodiscard]] int fileChannels() const noexcept { return numFileChannels; }
    /** Sample rate of the file (0 for silent()). */
    [[nodiscard]] double fileSampleRate() const noexcept { return sampleRate; }
    /** Length of one loop in samples (0 for silent()). */
    [[nodiscard]] std::int64_t lengthSamples() const noexcept { return samples.getNumSamples(); }
    /** The signal as delivered: testInputChannels channels (a mono file duplicated). Empty for silent(). */
    [[nodiscard]] const juce::AudioBuffer<float>& signal() const noexcept { return samples; }

private:
    TestAudioInput() = default;

    juce::File sourceFile;
    int numFileChannels = 0;
    double sampleRate = 0.0;
    juce::AudioBuffer<float> samples;
};
} // namespace vibe::audio
