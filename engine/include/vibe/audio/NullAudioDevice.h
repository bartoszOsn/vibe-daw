#pragma once

#include <juce_audio_devices/juce_audio_devices.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>

namespace vibe::audio
{
/** Type name of the real-time null device in juce::AudioDeviceManager. */
inline constexpr const char* nullDeviceTypeName = "Vibe Null";
/** The single device offered by NullRealtimeAudioIODeviceType. */
inline constexpr const char* nullDeviceName = "Null Output (real-time)";

inline constexpr double defaultNullSampleRate = 48000.0;
inline constexpr int defaultNullBufferSize = 256;

/**
    An output-only audio device without hardware (T-090).

    open() starts its own high-priority thread (a real-time thread where the OS allows it) that produces
    one block of `bufferSize` samples per buffer period, paced by std::chrono::steady_clock, and calls the
    attached juce::AudioIODeviceCallback with it. The output is discarded. So transport, meters and
    recording advance at real-time rate on machines without an audio device (CI, tests, `--headless`).

    Pacing policy: block n is due at `epoch + n * period` (absolute deadlines, no drift); the thread sleeps
    until the next deadline. If it is late (slow callback or late wake-up) it catches up with back-to-back
    blocks as long as the lag is at most max(8 periods, 50 ms); a larger lag is not caught up: the timeline
    restarts at "now" (the missed time is dropped, counted by getResyncCount()).

    An overrun is a callback that took longer than one buffer period (getOverrunCount(), also
    getXRunCount()); T-051 uses it to detect dropouts.

    The audio thread never allocates, locks, logs or does I/O: buffers are allocated in open(), counters
    are atomics, and attaching/detaching the callback uses a lock-free handshake (start/stop wait for an
    in-progress callback to finish instead of the audio thread taking a lock).

    open/close/start/stop are called from one control thread at a time (the message thread when used
    through juce::AudioDeviceManager).
*/
class NullRealtimeAudioIODevice final : public juce::AudioIODevice
{
public:
    NullRealtimeAudioIODevice();
    ~NullRealtimeAudioIODevice() override;

    NullRealtimeAudioIODevice (const NullRealtimeAudioIODevice&) = delete;
    NullRealtimeAudioIODevice& operator= (const NullRealtimeAudioIODevice&) = delete;

    juce::StringArray getOutputChannelNames() override;
    juce::StringArray getInputChannelNames() override;
    juce::Array<double> getAvailableSampleRates() override;
    juce::Array<int> getAvailableBufferSizes() override;
    int getDefaultBufferSize() override;

    /** Any sample rate in [8000, 384000] Hz and buffer size in [16, 8192] samples is accepted; 0 (or less)
        selects the defaults (48 kHz / 256). Input channels are ignored (no live input). */
    juce::String open (const juce::BigInteger& inputChannels, const juce::BigInteger& outputChannels, double sampleRate,
                       int bufferSizeSamples) override;
    /** Stops the callback (if any) and joins the audio thread. */
    void close() override;
    bool isOpen() override;

    void start (juce::AudioIODeviceCallback* callback) override;
    void stop() override;
    bool isPlaying() override;

    juce::String getLastError() override;
    int getCurrentBufferSizeSamples() override;
    double getCurrentSampleRate() override;
    int getCurrentBitDepth() override;
    juce::BigInteger getActiveOutputChannels() const override;
    juce::BigInteger getActiveInputChannels() const override;
    int getOutputLatencyInSamples() override;
    int getInputLatencyInSamples() override;
    int getXRunCount() const noexcept override;

    /** Number of times the attached callback has been called since the last open(). Thread-safe. */
    [[nodiscard]] std::uint64_t getCallbackCount() const noexcept;
    /** Callbacks that took longer than one buffer period, since the last open(). Thread-safe. */
    [[nodiscard]] std::uint64_t getOverrunCount() const noexcept;
    /** Times the pacing fell too far behind and restarted its timeline, since the last open(). Thread-safe. */
    [[nodiscard]] std::uint64_t getResyncCount() const noexcept;
    /** True if the audio thread got real-time scheduling (not possible in some containers). Always false on
        Windows, where the thread runs at the highest normal priority so that the process priority class is not
        raised to REALTIME (T-098). */
    [[nodiscard]] bool hasRealtimePriority() const noexcept;

private:
    class AudioThread;
    friend class AudioThread;

    /** The audio loop; runs on the audio thread until it is asked to exit. */
    void runAudioLoop (const juce::Thread& thread) noexcept;
    void processBlock() noexcept;
    /** Detaches the callback and waits until the audio thread is no longer inside it. */
    juce::AudioIODeviceCallback* detachCallback() noexcept;

    std::unique_ptr<AudioThread> audioThread;

    // Configuration; written by open() before the thread starts and read-only while it runs.
    double sampleRate = defaultNullSampleRate;
    int bufferSize = defaultNullBufferSize;
    juce::BigInteger activeOutputs;
    juce::AudioBuffer<float> outputBuffer;
    std::vector<float*> outputPointers;
    juce::String lastError;
    bool realtimePriority = false;

    std::atomic<juce::AudioIODeviceCallback*> callback{nullptr};
    std::atomic<bool> inCallback{false};
    std::atomic<std::uint64_t> callbackCount{0};
    std::atomic<std::uint64_t> overrunCount{0};
    std::atomic<std::uint64_t> resyncCount{0};

    JUCE_LEAK_DETECTOR (NullRealtimeAudioIODevice)
};

/** juce::AudioIODeviceType offering one NullRealtimeAudioIODevice (output only). Register it with
    juce::AudioDeviceManager::addAudioDeviceType. */
class NullRealtimeAudioIODeviceType final : public juce::AudioIODeviceType
{
public:
    NullRealtimeAudioIODeviceType();

    void scanForDevices() override {}
    juce::StringArray getDeviceNames (bool wantInputNames = false) const override;
    int getDefaultDeviceIndex (bool forInput) const override;
    int getIndexOfDevice (juce::AudioIODevice* device, bool asInput) const override;
    bool hasSeparateInputsAndOutputs() const override { return false; }
    /** Returns a new device the caller owns (JUCE API), or nullptr for an unknown name. */
    juce::AudioIODevice* createDevice (const juce::String& outputDeviceName,
                                       const juce::String& inputDeviceName) override;
};

/** The device as a NullRealtimeAudioIODevice, or nullptr if it is another kind of device. */
[[nodiscard]] NullRealtimeAudioIODevice* asNullRealtimeDevice (juce::AudioIODevice* device) noexcept;
} // namespace vibe::audio
