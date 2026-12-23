#pragma once

#include "vibe/audio/TestAudioInput.h"

#include <juce_audio_devices/juce_audio_devices.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <memory>
#include <vector>

namespace vibe::audio
{
/** Type name of the real-time null device in juce::AudioDeviceManager. */
inline constexpr const char* nullDeviceTypeName = "Vibe Null";
/** The single device offered by NullRealtimeAudioIODeviceType. */
inline constexpr const char* nullDeviceName = "Null Output (real-time)";

/** Type name of the T-069 test audio device type (registered only with `vibe-engine --test-devices`). */
inline constexpr const char* testDeviceTypeName = "Vibe Test";
/** The single device offered by the test device type: the null device plus file-backed inputs. */
inline constexpr const char* testDeviceName = "Vibe Test Audio (file input)";

inline constexpr double defaultNullSampleRate = 48000.0;
inline constexpr int defaultNullBufferSize = 256;

/**
    Receives every output block of a NullRealtimeAudioIODevice right after the attached callback filled it (T-072:
    the "master tap" with which tests listen to what the engine plays, including the metronome click). Called on the
    audio thread: implementations must not allocate, lock, log or do I/O.
*/
class OutputTap
{
public:
    virtual ~OutputTap() = default;

    /** `streamSample`: the device stream position of the block's first sample (0 at the last start()). */
    virtual void outputBlock (std::int64_t streamSample, const float* const* channels, int numChannels,
                              int numSamples) noexcept = 0;
};

/** T-073 test hook: the latency a test device reports (getInputLatencyInSamples / getOutputLatencyInSamples) and
    simulates, so tests can check that recording compensates it. The device reads the values when it opens. */
struct SimulatedLatency
{
    std::atomic<int> inputSamples{0};
    std::atomic<int> outputSamples{0};
};

/** T-116 test hook: emulates a coarse OS timer (Windows' default ~15.6 ms Sleep granularity). With a granularity g > 0
    the audio thread wakes only on multiples of g (from the device start), so blocks that became due meanwhile run
    back-to-back in bursts, as on Windows CI. 0 (default): wake at each block's deadline. Read when the device opens. */
struct SimulatedWakeGranularity
{
    std::atomic<int> microseconds{0};
};

/** What a NullRealtimeAudioIODevice(Type) is: the plain null device (default) or the T-069 test device. */
struct RealtimeDeviceOptions
{
    juce::String typeName = nullDeviceTypeName;
    juce::String deviceName = nullDeviceName;
    /** Test device only: the signal of its testInputChannels inputs. nullptr (null device): no inputs. */
    std::shared_ptr<const TestAudioInput> input;
    /** Optional: receives the stream position and wall-clock time of every block (test MIDI input timing). */
    std::shared_ptr<DeviceStreamClock> clock;
    /** Optional test hook (T-070, TestDevices::failNextOpens): while the count is positive, open() fails (and
        decrements it); a negative count fails every open(). */
    std::shared_ptr<std::atomic<int>> openFailures;
    /** Optional test hook (T-073, test device only): reported and simulated latency. A device with inputs then
        delivers the input signal inputSamples + outputSamples late (input at stream sample n = signal sample
        n - input - output): what a player in time with what they hear (output latency) produces at the input
        (input latency). Reported as is. */
    std::shared_ptr<SimulatedLatency> latency;
    /** Optional test hook (T-116): coarse wake-ups of the audio thread (SimulatedWakeGranularity). */
    std::shared_ptr<SimulatedWakeGranularity> wakeGranularity;

    /** The T-069 test device ("Vibe Test"): `input` feeds its inputs (TestAudioInput::silent() if nullptr). */
    [[nodiscard]] static RealtimeDeviceOptions testDevice (std::shared_ptr<const TestAudioInput> input,
                                                           std::shared_ptr<DeviceStreamClock> clock);
};

/**
    An output-only audio device without hardware (T-090).

    open() starts its own thread (highest normal priority, never real-time scheduling: T-098, T-106) that produces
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
    /** T-069: with `options.input` set, the device also has testInputChannels input channels ("Test In 1",
        "Test In 2") that play the input signal (TestAudioInput: the file in a loop from stream sample 0, stream
        samples counted from the last start()). Inputs and the clock are served on the audio thread without
        allocation, locks or I/O. */
    explicit NullRealtimeAudioIODevice (RealtimeDeviceOptions options);
    ~NullRealtimeAudioIODevice() override;

    NullRealtimeAudioIODevice (const NullRealtimeAudioIODevice&) = delete;
    NullRealtimeAudioIODevice& operator= (const NullRealtimeAudioIODevice&) = delete;

    juce::StringArray getOutputChannelNames() override;
    juce::StringArray getInputChannelNames() override;
    juce::Array<double> getAvailableSampleRates() override;
    juce::Array<int> getAvailableBufferSizes() override;
    int getDefaultBufferSize() override;

    /** Any sample rate in [8000, 384000] Hz and buffer size in [16, 8192] samples is accepted; 0 (or less)
        selects the defaults (48 kHz / 256). Input channels are ignored unless the device has inputs (T-069). */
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

    /** T-072: attaches `tap` (nullptr detaches) to receive every output block from now on. Returns once the audio
        thread no longer uses the previous tap, so the caller may destroy it afterwards. The tap must outlive its
        attachment. Call on the control thread (not the audio thread). */
    void setOutputTap (OutputTap* tap) noexcept;

    /** True for the T-069 test device (it has input channels). */
    [[nodiscard]] bool hasTestInputs() const noexcept { return deviceOptions.input != nullptr; }

    /** Number of times the attached callback has been called since the last open(). Thread-safe. */
    [[nodiscard]] std::uint64_t getCallbackCount() const noexcept;
    /** Callbacks that took longer than one buffer period, since the last open(). Thread-safe. */
    [[nodiscard]] std::uint64_t getOverrunCount() const noexcept;
    /** Times the pacing fell too far behind and restarted its timeline, since the last open(). Thread-safe. */
    [[nodiscard]] std::uint64_t getResyncCount() const noexcept;
    /** True if the audio thread got real-time scheduling. Always false: the thread runs at the highest normal
        priority, so that the process priority class is not raised to REALTIME on Windows (T-098) and the thread
        cannot starve the message thread on Tracktion's CRASH_TRACER spin lock on Linux/macOS (T-106). */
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
    const RealtimeDeviceOptions deviceOptions;

    // Configuration; written by open() before the thread starts and read-only while it runs.
    double sampleRate = defaultNullSampleRate;
    int bufferSize = defaultNullBufferSize;
    int inputLatency = 0;                         // T-073 SimulatedLatency, read at open()
    int outputLatency = 0;                        // T-073 SimulatedLatency, read at open()
    std::chrono::microseconds wakeGranularity{0}; // T-116 SimulatedWakeGranularity, read at open()
    juce::BigInteger activeOutputs;
    juce::BigInteger activeInputs;
    juce::AudioBuffer<float> outputBuffer;
    std::vector<float*> outputPointers;
    // T-069 inputs: all testInputChannels channels are produced; inputPointers holds the active ones.
    juce::AudioBuffer<float> inputBuffer;
    std::vector<float*> allInputPointers;
    std::vector<const float*> inputPointers;
    /** Stream sample of the next block; reset by start() before the callback is published, then audio thread only. */
    std::atomic<std::int64_t> streamPosition{0};
    juce::String lastError;
    bool realtimePriority = false;

    std::atomic<juce::AudioIODeviceCallback*> callback{nullptr};
    std::atomic<OutputTap*> outputTap{nullptr};
    std::atomic<bool> inCallback{false};
    std::atomic<std::uint64_t> callbackCount{0};
    std::atomic<std::uint64_t> overrunCount{0};
    std::atomic<std::uint64_t> resyncCount{0};

    JUCE_LEAK_DETECTOR (NullRealtimeAudioIODevice)
};

/** juce::AudioIODeviceType offering one NullRealtimeAudioIODevice (output only; with test options also the
    test device's input, T-069). Register it with juce::AudioDeviceManager::addAudioDeviceType. */
class NullRealtimeAudioIODeviceType final : public juce::AudioIODeviceType
{
public:
    NullRealtimeAudioIODeviceType();
    explicit NullRealtimeAudioIODeviceType (RealtimeDeviceOptions options);

    void scanForDevices() override {}
    juce::StringArray getDeviceNames (bool wantInputNames = false) const override;
    int getDefaultDeviceIndex (bool forInput) const override;
    int getIndexOfDevice (juce::AudioIODevice* device, bool asInput) const override;
    bool hasSeparateInputsAndOutputs() const override { return false; }
    /** Returns a new device the caller owns (JUCE API), or nullptr for an unknown name. */
    juce::AudioIODevice* createDevice (const juce::String& outputDeviceName,
                                       const juce::String& inputDeviceName) override;

private:
    const RealtimeDeviceOptions deviceOptions;
};

/** The device as a NullRealtimeAudioIODevice, or nullptr if it is another kind of device. */
[[nodiscard]] NullRealtimeAudioIODevice* asNullRealtimeDevice (juce::AudioIODevice* device) noexcept;
} // namespace vibe::audio
