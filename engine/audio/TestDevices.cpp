#include "vibe/audio/TestDevices.h"

#include "vibe/audio/AudioDeviceSettings.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <thread>
#include <utility>

namespace vibe::audio
{
juce::String testMidiInputDeviceId()
{
    // tracktion::DeviceManager::MIDIDeviceList names virtual MIDI devices "vmidiin_" + hex (name hash).
    return "vmidiin_" + juce::String::toHexString (juce::String (testMidiInputName).hashCode());
}

bool setTestMidiInputRegistered (tracktion::Engine& engine, bool registered, bool keepDeviceSettings)
{
    auto& storage = engine.getPropertyStorage();
    juce::StringArray names;
    names.addTokens (storage.getProperty (tracktion::SettingID::virtualmididevices).toString(), ";", {});
    names.removeEmptyStrings();

    const bool present = names.contains (testMidiInputName);
    bool changed = false;

    if (!registered && !keepDeviceSettings &&
        storage.getXmlPropertyItem (tracktion::SettingID::virtualmidiin, testMidiInputName) != nullptr)
    {
        // T-070: its settings (enabled) are kept across test-device runs, but never by an engine without them.
        storage.removePropertyItem (tracktion::SettingID::virtualmidiin, testMidiInputName);
        changed = true;
    }

    if (present == registered)
        return changed;

    if (registered)
        names.add (testMidiInputName);
    else
        names.removeString (testMidiInputName);

    storage.setProperty (tracktion::SettingID::virtualmididevices, names.joinIntoString (";"));
    return true;
}

bool discardStoredTestDeviceSetup (tracktion::Engine& engine)
{
    auto& storage = engine.getPropertyStorage();
    bool changed = false;

    // T-070: the user's choice (audio.setDevice) of the test device.
    auto& file = storage.getPropertiesFile();
    if (const auto choice = file.getXmlValue (audioDeviceSettingKey);
        choice != nullptr && choice->getStringAttribute ("type") == testDeviceTypeName)
    {
        file.removeValue (audioDeviceSettingKey);
        changed = true;
    }

    const auto setup = storage.getXmlProperty (tracktion::SettingID::audio_device_setup);
    if (setup == nullptr || setup->getStringAttribute ("deviceType") != testDeviceTypeName)
        return changed;

    storage.removeProperty (tracktion::SettingID::audio_device_setup);
    storage.removePropertyItem (tracktion::SettingID::audiosettings, testDeviceTypeName);
    return true;
}

//==============================================================================
std::string TestMidiInput::validate (const TestMidiEvent& event)
{
    if (event.size < 1 || event.size > 3)
        return "a MIDI event has 1 to 3 bytes";

    const auto status = event.bytes[0];
    if (status < 0x80)
        return "the first byte of a MIDI event must be a status byte (0x80-0xFF)";
    if (status == 0xF0 || status == 0xF7)
        return "SysEx is not supported by the test MIDI input";

    int expected = 0;
    if (status < 0xF0)
        expected = (status & 0xF0) == 0xC0 || (status & 0xF0) == 0xD0 ? 2 : 3;
    else if (status == 0xF1 || status == 0xF3)
        expected = 2;
    else if (status == 0xF2)
        expected = 3;
    else
        expected = 1;

    if (event.size != expected)
        return "status byte " + std::to_string (status) + " needs " + std::to_string (expected) + " bytes";

    for (int i = 1; i < event.size; ++i)
        if (event.bytes[static_cast<size_t> (i)] >= 0x80)
            return "MIDI data bytes must be below 0x80";

    return {};
}

class TestMidiInput::DeliveryThread final : public juce::Thread
{
public:
    explicit DeliveryThread (TestMidiInput& ownerToUse)
        : juce::Thread ("Vibe test MIDI")
        , owner (ownerToUse)
    {
    }

    ~DeliveryThread() override { stopThread (-1); }

    DeliveryThread (const DeliveryThread&) = delete;
    DeliveryThread& operator= (const DeliveryThread&) = delete;

    void run() override { owner.runDelivery (*this); }

private:
    TestMidiInput& owner;
};

TestMidiInput::TestMidiInput (tracktion::Engine& engineToUse, std::shared_ptr<const DeviceStreamClock> clockToUse)
    : engine (engineToUse)
    , clock (std::move (clockToUse))
    , deliveryThread (std::make_unique<DeliveryThread> (*this))
{
    deliveryThread->startThread (juce::Thread::Priority::high);
}

TestMidiInput::~TestMidiInput()
{
    deliveryThread->signalThreadShouldExit();
    deliveryThread->notify();
    deliveryThread->stopThread (-1);
}

TestMidiInput::InjectResult TestMidiInput::inject (std::span<const TestMidiEvent> events, bool relativeToNow)
{
    InjectResult result;
    const auto snapshot = clock->read();
    result.referenceSample = snapshot.has_value() ? snapshot->blockStartSample : -1;

    for (const auto& event : events)
    {
        if (auto error = validate (event); !error.empty())
        {
            result.error = std::move (error);
            return result;
        }
    }

    if (relativeToNow && !snapshot.has_value())
    {
        result.error = "the test audio device is not streaming, so there is no current stream position";
        return result;
    }

    // The stream the events belong to: the snapshot's for relative times; otherwise the running stream, or the next
    // one while the device is not streaming.
    std::uint64_t epoch = 0;
    if (relativeToNow)
    {
        epoch = snapshot->epoch;
    }
    else
    {
        const auto streamState = clock->state();
        epoch = streamState.running ? streamState.epoch : streamState.epoch + 1;
    }

    {
        const std::scoped_lock lock (producerMutex);
        if (fifo.getFreeSpace() < static_cast<int> (events.size()))
        {
            result.error = "the test MIDI input queue is full";
            return result;
        }

        const auto scope = fifo.write (static_cast<int> (events.size()));
        size_t source = 0;
        scope.forEach (
            [&] (int index)
            {
                auto event = events[source++];
                if (relativeToNow)
                    event.sampleTime += snapshot->blockStartSample;
                fifoStorage[static_cast<size_t> (index)] = QueuedEvent{event, epoch};
            });
    }

    deliveryThread->notify();
    return result;
}

bool TestMidiInput::isQuiet (const DeviceStreamClock::Snapshot& latest) const noexcept
{
    if (clock->processedBlockStart() != latest.blockStartSample)
        return false; // Tracktion is inside the callback of the latest block (or has not handled any yet)

    const auto blockMs = static_cast<double> (latest.blockSamples) * 1000.0 / latest.sampleRate;
    const auto guardMs = std::min (quietGuardMs, blockMs * 0.25);
    return juce::Time::getMillisecondCounterHiRes() < latest.blockStartWallMs + blockMs - guardMs;
}

void TestMidiInput::runDelivery (juce::Thread& thread)
{
    std::vector<QueuedEvent> pending; // sorted by sampleTime (stable: injection order for equal times)
    pending.reserve (static_cast<size_t> (fifoCapacity));

    while (!thread.threadShouldExit())
    {
        {
            const auto scope = fifo.read (fifo.getNumReady());
            scope.forEach (
                [&] (int index)
                {
                    const auto& queued = fifoStorage[static_cast<size_t> (index)];
                    const auto at = std::upper_bound (pending.begin(), pending.end(), queued.event.sampleTime,
                                                      [] (std::int64_t time, const QueuedEvent& e)
                                                      { return time < e.event.sampleTime; });
                    pending.insert (at, queued);
                });
        }

        double waitMs = 50.0;
        bool waitForQuiet = false;
        const auto snapshot = clock->read();

        // T-070: discard events of a stream that has restarted or stopped (their sample times belong to it).
        {
            const auto streamState = clock->state();
            const auto currentEpoch = snapshot.has_value() ? snapshot->epoch : streamState.epoch;
            const bool running = snapshot.has_value() || streamState.running;
            const auto stale = [&] (const QueuedEvent& e)
            { return running ? e.epoch < currentEpoch : e.epoch <= currentEpoch; };
            const auto removed = std::erase_if (pending, stale);
            if (removed > 0)
                discarded.fetch_add (static_cast<std::uint64_t> (removed));
        }

        if (snapshot.has_value() && !pending.empty())
        {
            const auto dueWallMs = [] (const DeviceStreamClock::Snapshot& s, std::int64_t sample)
            { return s.blockStartWallMs + static_cast<double> (sample - s.blockStartSample) * 1000.0 / s.sampleRate; };

            const auto device = [this]() -> std::shared_ptr<tracktion::MidiInputDevice>
            {
                const auto id = testMidiInputDeviceId();
                for (auto& candidate : engine.getDeviceManager().getMidiInDevices())
                    if (candidate != nullptr && candidate->getDeviceID() == id)
                        return candidate;
                return nullptr;
            }();

            size_t done = 0;
            while (done < pending.size() &&
                   dueWallMs (*snapshot, pending[done].event.sampleTime) <= juce::Time::getMillisecondCounterHiRes())
            {
                const auto& event = pending[done].event;
                if (device == nullptr)
                {
                    dropped.fetch_add (1);
                    ++done;
                    continue;
                }

                // Deliver only while Tracktion's per-block state is stable (see the class comment); otherwise
                // wait for the block boundary to pass (the timestamp does not depend on when we deliver).
                const auto latest = clock->read();
                if (!latest.has_value() || latest->epoch != snapshot->epoch || !isQuiet (*latest))
                {
                    waitForQuiet = true;
                    break;
                }

                // Tracktion adds the device's adjustSecs to the timestamp (MidiInputDevice::handleIncomingMessage):
                // subtracting the same value makes the message carry exactly the stream time of its sample.
                const auto streamSeconds =
                    static_cast<double> (event.sampleTime - clock->tracktionOffset()) / latest->sampleRate;
                const juce::MidiMessage message (event.bytes.data(), event.size,
                                                 streamSeconds - device->getAdjustSecs());
                device->handleIncomingMidiMessage (message, device->getMPESourceID());
                delivered.fetch_add (1);
                ++done;
            }
            pending.erase (pending.begin(), pending.begin() + static_cast<std::ptrdiff_t> (done));

            if (waitForQuiet)
                waitMs = 0.0;
            else if (!pending.empty())
                waitMs = std::clamp (dueWallMs (*snapshot, pending.front().event.sampleTime) -
                                         juce::Time::getMillisecondCounterHiRes(),
                                     0.0, 50.0);
        }
        else if (!pending.empty())
        {
            waitMs = 5.0; // not streaming (yet): check again soon
        }

        if (waitForQuiet)
            std::this_thread::sleep_for (std::chrono::microseconds (quietPollMicroseconds));
        else if (waitMs > 0.0)
            thread.wait (waitMs);
    }
}

//==============================================================================
InputTap::InputTap (int numChannels, int capacitySamples, std::shared_ptr<const DeviceStreamClock> clockToUse)
    : clock (std::move (clockToUse))
    , samples (std::max (numChannels, 1), std::max (capacitySamples, 1))
{
    samples.clear();
}

void InputTap::acceptInputBuffer (choc::buffer::ChannelArrayView<float> block)
{
    const auto already = captured.load (std::memory_order_relaxed);
    const auto capacity = samples.getNumSamples();
    if (already >= capacity)
        return;

    const auto numFrames = static_cast<int> (block.getNumFrames());
    const auto numChannels = static_cast<int> (block.getNumChannels());

    if (already == 0)
    {
        channels.store (numChannels, std::memory_order_relaxed);
        if (clock != nullptr)
            if (const auto snapshot = clock->read())
                firstSample.store (snapshot->blockStartSample, std::memory_order_relaxed);
    }

    const auto toCopy = std::min (numFrames, capacity - already);
    for (int channel = 0; channel < std::min (numChannels, samples.getNumChannels()); ++channel)
        juce::FloatVectorOperations::copy (
            samples.getWritePointer (channel, already),
            block.getChannel (static_cast<choc::buffer::ChannelCount> (channel)).data.data, toCopy);

    captured.store (already + toCopy, std::memory_order_release);
}

//==============================================================================
/** Runs after Tracktion's audio callback in each block: Tracktion's stream time is then the end of the block it just
    processed (or unchanged if it skipped the block). Audio thread; reads Tracktion's stream time on the thread that
    writes it, no allocation or locks. */
class TestDevices::OffsetProbe final : public juce::AudioIODeviceCallback
{
public:
    OffsetProbe (tracktion::DeviceManager& dm, std::shared_ptr<DeviceStreamClock> c)
        : deviceManager (dm)
        , clock (std::move (c))
    {
    }

    void audioDeviceIOCallbackWithContext (const float* const*, int, float* const* outputChannelData,
                                           int numOutputChannels, int numSamples,
                                           const juce::AudioIODeviceCallbackContext&) override
    {
        // juce::AudioDeviceManager hands every callback after the first an uncleared scratch buffer and adds it
        // into the device output: write silence so the probe contributes nothing (T-069 review).
        for (int channel = 0; channel < numOutputChannels; ++channel)
            if (outputChannelData != nullptr && outputChannelData[channel] != nullptr)
                juce::FloatVectorOperations::clear (outputChannelData[channel], numSamples);

        const auto snapshot = clock->read();
        if (!snapshot.has_value())
            return;

        // Tracktion skips blocks without advancing its stream time (which only grows): then keep the last
        // processed block's offset.
        const auto streamEnd = deviceManager.getCurrentStreamTime();
        if (streamEnd > lastStreamEnd)
        {
            lastStreamEnd = streamEnd;
            const auto tracktionEnd = static_cast<std::int64_t> (std::llround (streamEnd * snapshot->sampleRate));
            clock->setTracktionOffset (snapshot->blockStartSample + numSamples - tracktionEnd);
        }
        clock->markProcessed (snapshot->blockStartSample);
    }

    void audioDeviceAboutToStart (juce::AudioIODevice*) override { lastStreamEnd = -1.0; }
    void audioDeviceStopped() override {}

private:
    tracktion::DeviceManager& deviceManager;
    const std::shared_ptr<DeviceStreamClock> clock;
    double lastStreamEnd = -1.0;
};

TestDevices::TestDevices (tracktion::Engine& engine, std::shared_ptr<const TestAudioInput> inputToUse)
    : input (inputToUse != nullptr ? std::move (inputToUse) : TestAudioInput::silent())
    , midi (engine, streamClock)
{
}

TestDevices::~TestDevices()
{
    detach();
}

void TestDevices::attach (tracktion::DeviceManager& deviceManager)
{
    detach();
    probe = std::make_unique<OffsetProbe> (deviceManager, streamClock);
    attachedTo = &deviceManager;
    deviceManager.deviceManager.addAudioCallback (probe.get());
}

void TestDevices::detach()
{
    if (attachedTo != nullptr && probe != nullptr)
        attachedTo->deviceManager.removeAudioCallback (probe.get());
    attachedTo = nullptr;
    probe.reset();
}

RealtimeDeviceOptions TestDevices::deviceOptions() const
{
    auto options = RealtimeDeviceOptions::testDevice (input, streamClock);
    options.openFailures = openFailures;
    options.latency = simulatedLatency;
    options.wakeGranularity = simulatedWakeGranularity;
    return options;
}
} // namespace vibe::audio
