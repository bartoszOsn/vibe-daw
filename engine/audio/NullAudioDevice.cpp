#include "vibe/audio/NullAudioDevice.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <thread>

namespace vibe::audio
{
namespace
{
using Clock = std::chrono::steady_clock;

constexpr int numOutputChannels = 2;
constexpr double minSampleRate = 8000.0;
constexpr double maxSampleRate = 384000.0;
constexpr int minBufferSize = 16;
constexpr int maxBufferSize = 8192;
/** Lateness that is still caught up with back-to-back blocks: max(8 periods, 50 ms). */
constexpr int maxCatchUpPeriods = 8;
constexpr auto minCatchUpLag = std::chrono::milliseconds (50);

static_assert (std::atomic<juce::AudioIODeviceCallback*>::is_always_lock_free);
static_assert (std::atomic<std::uint64_t>::is_always_lock_free);
static_assert (std::atomic<bool>::is_always_lock_free);

/** Wall-clock duration of `samples` samples (nanosecond precision, computed without accumulating error). */
Clock::duration durationOfSamples (std::int64_t samples, double sampleRate) noexcept
{
    const auto nanos = std::llround (static_cast<double> (samples) * 1.0e9 / sampleRate);
    return std::chrono::duration_cast<Clock::duration> (std::chrono::nanoseconds (nanos));
}
} // namespace

//==============================================================================
class NullRealtimeAudioIODevice::AudioThread final : public juce::Thread
{
public:
    explicit AudioThread (NullRealtimeAudioIODevice& d)
        : juce::Thread ("Vibe null audio")
        , device (d)
    {
    }

    ~AudioThread() override { stopThread (-1); }

    AudioThread (const AudioThread&) = delete;
    AudioThread& operator= (const AudioThread&) = delete;

    void run() override { device.runAudioLoop (*this); }

private:
    NullRealtimeAudioIODevice& device;
};

//==============================================================================
RealtimeDeviceOptions RealtimeDeviceOptions::testDevice (std::shared_ptr<const TestAudioInput> input,
                                                         std::shared_ptr<DeviceStreamClock> clock)
{
    RealtimeDeviceOptions options;
    options.typeName = testDeviceTypeName;
    options.deviceName = testDeviceName;
    options.input = input != nullptr ? std::move (input) : TestAudioInput::silent();
    options.clock = std::move (clock);
    return options;
}

//==============================================================================
NullRealtimeAudioIODevice::NullRealtimeAudioIODevice()
    : NullRealtimeAudioIODevice (RealtimeDeviceOptions{})
{
}

NullRealtimeAudioIODevice::NullRealtimeAudioIODevice (RealtimeDeviceOptions options)
    : juce::AudioIODevice (options.deviceName, options.typeName)
    , deviceOptions (std::move (options))
{
}

NullRealtimeAudioIODevice::~NullRealtimeAudioIODevice()
{
    close();
}

juce::StringArray NullRealtimeAudioIODevice::getOutputChannelNames()
{
    return {"Output 1", "Output 2"};
}

juce::StringArray NullRealtimeAudioIODevice::getInputChannelNames()
{
    if (!hasTestInputs())
        return {};

    juce::StringArray names;
    for (int i = 0; i < testInputChannels; ++i)
        names.add ("Test In " + juce::String (i + 1));
    return names;
}

juce::Array<double> NullRealtimeAudioIODevice::getAvailableSampleRates()
{
    return {44100.0, 48000.0, 88200.0, 96000.0, 176400.0, 192000.0};
}

juce::Array<int> NullRealtimeAudioIODevice::getAvailableBufferSizes()
{
    return {32, 64, 128, 256, 512, 1024, 2048, 4096};
}

int NullRealtimeAudioIODevice::getDefaultBufferSize()
{
    return defaultNullBufferSize;
}

juce::String NullRealtimeAudioIODevice::open (const juce::BigInteger& inputChannels,
                                              const juce::BigInteger& outputChannels, double newSampleRate,
                                              int bufferSizeSamples)
{
    close();
    lastError.clear();

    const auto rate = newSampleRate > 0.0 ? newSampleRate : defaultNullSampleRate;
    const auto size = bufferSizeSamples > 0 ? bufferSizeSamples : defaultNullBufferSize;

    if (deviceOptions.openFailures != nullptr && deviceOptions.openFailures->load() != 0)
    {
        if (deviceOptions.openFailures->load() > 0)
            --*deviceOptions.openFailures;
        lastError = "the device refused to open (test hook)";
    }
    else if (!(rate >= minSampleRate && rate <= maxSampleRate))
        lastError = "Unsupported sample rate: " + juce::String (rate);
    else if (size < minBufferSize || size > maxBufferSize)
        lastError = "Unsupported buffer size: " + juce::String (size);

    if (lastError.isNotEmpty())
        return lastError;

    sampleRate = rate;
    bufferSize = size;
    inputLatency = deviceOptions.latency != nullptr ? std::max (0, deviceOptions.latency->inputSamples.load()) : 0;
    outputLatency = deviceOptions.latency != nullptr ? std::max (0, deviceOptions.latency->outputSamples.load()) : 0;
    wakeGranularity = std::chrono::microseconds (deviceOptions.wakeGranularity != nullptr
                                                     ? std::max (0, deviceOptions.wakeGranularity->microseconds.load())
                                                     : 0);

    activeOutputs = outputChannels;
    activeOutputs.setRange (numOutputChannels, activeOutputs.getHighestBit() + 1, false);

    // All buffers the audio thread touches are allocated here, never in the callback path.
    const auto numActive = activeOutputs.countNumberOfSetBits();
    outputBuffer.setSize (std::max (numActive, 1), bufferSize);
    outputPointers.assign (static_cast<size_t> (numActive), nullptr);
    for (int i = 0; i < numActive; ++i)
        outputPointers[static_cast<size_t> (i)] = outputBuffer.getWritePointer (i);

    // T-069 inputs: every input channel is produced into inputBuffer; the callback gets the active ones.
    activeInputs.clear();
    inputPointers.clear();
    allInputPointers.clear();
    if (hasTestInputs())
    {
        activeInputs = inputChannels;
        activeInputs.setRange (testInputChannels, activeInputs.getHighestBit() + 1, false);
        inputBuffer.setSize (testInputChannels, bufferSize);
        inputBuffer.clear();
        for (int i = 0; i < testInputChannels; ++i)
        {
            allInputPointers.push_back (inputBuffer.getWritePointer (i));
            if (activeInputs[i])
                inputPointers.push_back (inputBuffer.getReadPointer (i));
        }
    }

    callbackCount.store (0);
    overrunCount.store (0);
    resyncCount.store (0);

    audioThread = std::make_unique<AudioThread> (*this);

    // T-098: on Windows, Thread::startRealtimeThread also calls Process::setPriority (RealtimePriority), which moves
    // the whole process into REALTIME_PRIORITY_CLASS for good. Every test process (and `--headless`) would then
    // starve the low-priority threads of other processes.
    // T-106: on Linux (and macOS) a real-time thread starves the message thread through Tracktion's CRASH_TRACER: it
    // guards one global array with a juce::SpinLock that both threads take (the audio thread in every
    // DeviceManager callback). A message thread preempted by the audio thread while holding it cannot run again on
    // that CPU, because the spinning real-time thread's sched_yield() does not yield to normal threads, until the
    // kernel throttles real-time threads (~950 ms on Linux). On a loaded machine that froze version loads, A/B
    // toggles and the play head for ~1 s.
    // The output is discarded, so the highest normal thread priority is enough everywhere; the spinning audio thread
    // then yields the CPU to the lock holder. System devices are not affected.
    realtimePriority = false;
    if (!audioThread->startThread (juce::Thread::Priority::highest))
    {
        audioThread.reset();
        lastError = "Cannot start the null audio device thread";
    }

    return lastError;
}

void NullRealtimeAudioIODevice::close()
{
    stop();

    if (audioThread != nullptr)
    {
        // The loop checks threadShouldExit() at least once per buffer period (<= 8192 / 8000 s).
        audioThread->stopThread (-1);
        audioThread.reset();
    }
}

bool NullRealtimeAudioIODevice::isOpen()
{
    return audioThread != nullptr;
}

void NullRealtimeAudioIODevice::start (juce::AudioIODeviceCallback* newCallback)
{
    if (newCallback == nullptr || !isOpen())
        return;

    if (callback.load() == newCallback)
        return;

    stop();
    newCallback->audioDeviceAboutToStart (this);
    // The stream restarts at sample 0 with every callback, as Tracktion's stream time does (T-069). No callback is
    // attached here, so the audio thread does not touch the position until the store below publishes it.
    streamPosition.store (0, std::memory_order_relaxed);
    if (deviceOptions.clock != nullptr)
        deviceOptions.clock->start (sampleRate);
    callback.store (newCallback);
}

void NullRealtimeAudioIODevice::stop()
{
    if (auto* old = detachCallback())
    {
        if (deviceOptions.clock != nullptr)
            deviceOptions.clock->stop();
        old->audioDeviceStopped();
    }
}

bool NullRealtimeAudioIODevice::isPlaying()
{
    return callback.load() != nullptr;
}

juce::AudioIODeviceCallback* NullRealtimeAudioIODevice::detachCallback() noexcept
{
    // Handshake with processBlock() (both sides sequentially consistent): after the exchange, the audio
    // thread either already announced inCallback (and we wait for it to leave) or will read nullptr.
    auto* old = callback.exchange (nullptr);

    while (inCallback.load())
        std::this_thread::yield();

    return old;
}

void NullRealtimeAudioIODevice::setOutputTap (OutputTap* tap) noexcept
{
    // Same handshake as detachCallback(): processBlock() reads the tap only while inCallback is set.
    outputTap.exchange (tap);

    while (inCallback.load())
        std::this_thread::yield();
}

juce::String NullRealtimeAudioIODevice::getLastError()
{
    return lastError;
}

int NullRealtimeAudioIODevice::getCurrentBufferSizeSamples()
{
    return bufferSize;
}

double NullRealtimeAudioIODevice::getCurrentSampleRate()
{
    return sampleRate;
}

int NullRealtimeAudioIODevice::getCurrentBitDepth()
{
    return 32;
}

juce::BigInteger NullRealtimeAudioIODevice::getActiveOutputChannels() const
{
    return activeOutputs;
}

juce::BigInteger NullRealtimeAudioIODevice::getActiveInputChannels() const
{
    return activeInputs;
}

int NullRealtimeAudioIODevice::getOutputLatencyInSamples()
{
    return outputLatency;
}

int NullRealtimeAudioIODevice::getInputLatencyInSamples()
{
    return inputLatency;
}

int NullRealtimeAudioIODevice::getXRunCount() const noexcept
{
    return static_cast<int> (std::min<std::uint64_t> (overrunCount.load (std::memory_order_relaxed),
                                                      static_cast<std::uint64_t> (std::numeric_limits<int>::max())));
}

std::uint64_t NullRealtimeAudioIODevice::getCallbackCount() const noexcept
{
    return callbackCount.load (std::memory_order_relaxed);
}

std::uint64_t NullRealtimeAudioIODevice::getOverrunCount() const noexcept
{
    return overrunCount.load (std::memory_order_relaxed);
}

std::uint64_t NullRealtimeAudioIODevice::getResyncCount() const noexcept
{
    return resyncCount.load (std::memory_order_relaxed);
}

bool NullRealtimeAudioIODevice::hasRealtimePriority() const noexcept
{
    return realtimePriority;
}

//==============================================================================
// Audio thread. Everything below runs without allocation, locks, logging or I/O.

void NullRealtimeAudioIODevice::processBlock() noexcept
{
    // Raw clear (AudioBuffer::clear() would trust its isClear flag, which callbacks writing through the
    // channel pointers do not reset).
    for (auto* channel : outputPointers)
        juce::FloatVectorOperations::clear (channel, bufferSize);

    inCallback.store (true);

    if (auto* cb = callback.load())
    {
        const auto blockStart = streamPosition.load (std::memory_order_relaxed);

        if (deviceOptions.input != nullptr)
            deviceOptions.input->read (blockStart - inputLatency - outputLatency, allInputPointers.data(),
                                       testInputChannels, bufferSize);

        if (deviceOptions.clock != nullptr)
            deviceOptions.clock->publish (blockStart, bufferSize, juce::Time::getMillisecondCounterHiRes());

        const juce::AudioIODeviceCallbackContext context;
        cb->audioDeviceIOCallbackWithContext (inputPointers.empty() ? nullptr : inputPointers.data(),
                                              static_cast<int> (inputPointers.size()), outputPointers.data(),
                                              static_cast<int> (outputPointers.size()), bufferSize, context);
        if (auto* tap = outputTap.load())
            tap->outputBlock (blockStart, outputPointers.data(), static_cast<int> (outputPointers.size()), bufferSize);
        streamPosition.store (blockStart + bufferSize, std::memory_order_relaxed);
        callbackCount.fetch_add (1, std::memory_order_relaxed);
    }

    inCallback.store (false);
    // The output is discarded.
}

void NullRealtimeAudioIODevice::runAudioLoop (const juce::Thread& thread) noexcept
{
    const auto period = durationOfSamples (bufferSize, sampleRate);
    const auto maxLag = std::max<Clock::duration> (period * maxCatchUpPeriods, minCatchUpLag);

    auto epoch = Clock::now();
    std::int64_t blocksSinceEpoch = 0;

    while (!thread.threadShouldExit())
    {
        const auto blockStart = Clock::now();
        processBlock();
        const auto blockEnd = Clock::now();

        if (blockEnd - blockStart > period)
            overrunCount.fetch_add (1, std::memory_order_relaxed);

        ++blocksSinceEpoch;
        const auto nextDeadline = epoch + durationOfSamples (blocksSinceEpoch * bufferSize, sampleRate);

        if (blockEnd - nextDeadline > maxLag)
        {
            // Too far behind: do not burst through the backlog; restart the timeline now.
            resyncCount.fetch_add (1, std::memory_order_relaxed);
            epoch = blockEnd;
            blocksSinceEpoch = 0;
            continue;
        }

        if (nextDeadline > blockEnd)
        {
            auto wakeAt = nextDeadline;
            if (wakeGranularity.count() > 0)
            {
                // T-116: the next multiple of the granularity at or after the deadline (a coarse OS timer).
                const auto ticks = (nextDeadline - epoch + wakeGranularity - Clock::duration (1)) / wakeGranularity;
                wakeAt = epoch + ticks * std::chrono::duration_cast<Clock::duration> (wakeGranularity);
            }
            std::this_thread::sleep_until (wakeAt);
        }
    }
}

//==============================================================================
NullRealtimeAudioIODeviceType::NullRealtimeAudioIODeviceType()
    : NullRealtimeAudioIODeviceType (RealtimeDeviceOptions{})
{
}

NullRealtimeAudioIODeviceType::NullRealtimeAudioIODeviceType (RealtimeDeviceOptions options)
    : juce::AudioIODeviceType (options.typeName)
    , deviceOptions (std::move (options))
{
}

juce::StringArray NullRealtimeAudioIODeviceType::getDeviceNames (bool wantInputNames) const
{
    if (wantInputNames && deviceOptions.input == nullptr)
        return {};

    return {deviceOptions.deviceName};
}

int NullRealtimeAudioIODeviceType::getDefaultDeviceIndex (bool forInput) const
{
    return (forInput && deviceOptions.input == nullptr) ? -1 : 0;
}

int NullRealtimeAudioIODeviceType::getIndexOfDevice (juce::AudioIODevice* device, bool asInput) const
{
    const auto* realtime = asNullRealtimeDevice (device);
    if (realtime == nullptr || device->getTypeName() != getTypeName())
        return -1;
    return (!asInput || deviceOptions.input != nullptr) ? 0 : -1;
}

juce::AudioIODevice* NullRealtimeAudioIODeviceType::createDevice (const juce::String& outputDeviceName,
                                                                  const juce::String& inputDeviceName)
{
    const auto& name = deviceOptions.deviceName;
    const bool outputOk = outputDeviceName.isEmpty() || outputDeviceName == name;
    const bool inputOk = inputDeviceName.isEmpty() || (deviceOptions.input != nullptr && inputDeviceName == name);

    if (!outputOk || !inputOk || (outputDeviceName.isEmpty() && inputDeviceName.isEmpty()))
        return nullptr;

    // JUCE's AudioIODeviceType API transfers ownership of a raw pointer to the caller.
    return std::make_unique<NullRealtimeAudioIODevice> (deviceOptions).release();
}

NullRealtimeAudioIODevice* asNullRealtimeDevice (juce::AudioIODevice* device) noexcept
{
    return dynamic_cast<NullRealtimeAudioIODevice*> (device);
}
} // namespace vibe::audio
