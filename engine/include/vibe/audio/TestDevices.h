#pragma once

#include "vibe/audio/MidiControllers.h"
#include "vibe/audio/NullAudioDevice.h"
#include "vibe/audio/TestAudioInput.h"

#include <tracktion_engine/tracktion_engine.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace vibe::audio
{
/** Name of the T-069 virtual MIDI input (a Tracktion virtual MIDI input device). */
inline constexpr const char* testMidiInputName = "Vibe Test MIDI In";

/** The Tracktion device ID of the test MIDI input ("vmidiin_<hash of the name>", as Tracktion builds it), or of another
    virtual input. */
[[nodiscard]] juce::String testMidiInputDeviceId (const juce::String& name = testMidiInputName);

/** Adds (true) or removes (false) the test MIDI input from Tracktion's list of virtual MIDI devices in the engine
    settings. Tracktion builds its virtual MIDI devices from that persisted list, so EngineHost adds it only with
    test devices and removes it otherwise (also a leftover of a crashed test-device run). Removing it also removes
    its device settings (enabled, T-070) unless `keepDeviceSettings` (a test-device engine shutting down keeps them for
    the next test-device run; an engine without test devices always removes them). Returns true if the settings
    changed. Message thread, before DeviceManager::initialise() (or followed by a MIDI rescan). */
bool setTestMidiInputRegistered (tracktion::Engine& engine, bool registered, bool keepDeviceSettings = false);

/** T-190: makes `names` the further virtual MIDI inputs of a test-device run in Tracktion's list (as
    setTestMidiInputRegistered does for the test MIDI input); empty = none, which also removes the leftovers of a killed
    run. Message thread, before DeviceManager::initialise() (or followed by a MIDI rescan). */
void setTestMidiPortsRegistered (tracktion::Engine& engine, const juce::StringArray& names);

/** Removes a stored audio device setup of the test device type ("Vibe Test", persisted by Tracktion after a
    test-device run) and a stored audio.setDevice choice of it (T-070, audio::audioDeviceSettingKey) from the engine
    settings, so an engine without test devices never starts from it and falls back to its normal device. Other stored
    setups are kept. Returns true if the settings changed. Message thread, before DeviceManager::initialise(). */
bool discardStoredTestDeviceSetup (tracktion::Engine& engine);

/** One MIDI event for the test MIDI input: 1-3 bytes of a channel or system common/real-time message, or a complete
    short SysEx (T-190: MIDI Machine Control, F0 ... F7, at most 8 bytes), due at stream sample `sampleTime` of the test
   audio device (DeviceStreamClock: device stream samples, not Tracktion's stream time). */
struct TestMidiEvent
{
    std::int64_t sampleTime = 0;
    std::array<std::uint8_t, 8> bytes{};
    int size = 0;
};

/**
    The T-069 virtual MIDI input: tests inject MIDI events with sample-accurate timestamps (stream samples of the
    test audio device); they arrive at the Tracktion MIDI input device "Vibe Test MIDI In" like messages from a
    hardware MIDI port, at their due time, stamped with the exact stream time of their sample.

    Path: inject() (any thread but the audio thread) pushes into a lock-free single-producer/single-consumer FIFO
    (producers are serialised by a mutex; the audio thread is never involved). A delivery thread ("Vibe test MIDI",
    like a MIDI driver thread) keeps the pending events sorted, sleeps until the next one is due on the wall clock
    and hands it to tracktion::MidiInputDevice::handleIncomingMidiMessage.

    Timestamps are deterministic, independent of when the delivery thread runs: Tracktion stamps an incoming message
    with `timestamp + adjustSecs`, where adjustSecs is a per-device value it sets at the start of each block (its
    stream time minus its own wall-clock reading). The delivery thread reads that same value and sets
    timestamp = (sampleTime - DeviceStreamClock::tracktionOffset()) / sampleRate - adjustSecs, so the message gets
    exactly Tracktion's stream time of device sample sampleTime. (Deriving the timestamp from the device's wall clock
    instead would add the difference between two wall-clock readings in the audio callback, and the pacing jitter of
    a block that starts in between: up to milliseconds under load.) adjustSecs and tracktionOffset() change only
    inside the audio callback, so the delivery thread stamps and hands over a message under JUCE's audio callback lock
    (T-194: checking that no block is due soon was not enough, the thread could be interrupted between the two on a
    busy machine). The audio thread of the test device then waits; its stream loses no sample. An event is only
    delivered once Tracktion has handled a block of the stream (DeviceStreamClock::processedBlockStart()).

    Events whose time has already passed are delivered at once with their (past) timestamp. Events are dropped (and
    counted) while the Tracktion device does not exist (e.g. before the MIDI device list has settled at start-up).

    T-070: an event belongs to one stream of the test audio device (DeviceStreamClock::Snapshot::epoch): the one
    running when it was injected, or the next one if the device was not streaming. Its sample time means nothing in
    another stream (stream samples restart at 0 with every device start), so when the device restarts (e.g.
    audio.setDevice changes the buffer size) or stops (e.g. switched to "Vibe Null") before the event is due, the
    event is discarded (discardedCount()) instead of being delivered at a wrong time.

    T-190: further virtual inputs ("ports", e.g. the control port of a keyboard) can be given by name. As a
    MidiPortBackend they can be opened by MidiControllers like hardware ports: an opened port gets its messages here
    instead of Tracktion.
*/
class TestMidiInput final : public MidiPortBackend
{
public:
    /** Capacity of the injection FIFO (events not yet taken by the delivery thread). */
    static constexpr int fifoCapacity = 4096;

    TestMidiInput (tracktion::Engine& engine, std::shared_ptr<const DeviceStreamClock> clock,
                   const juce::StringArray& furtherPorts = {});
    ~TestMidiInput() override;

    TestMidiInput (const TestMidiInput&) = delete;
    TestMidiInput& operator= (const TestMidiInput&) = delete;

    struct InjectResult
    {
        /** Empty on success; otherwise why nothing was queued. */
        std::string error;
        /** The stream sample the events were relative to (relativeToNow) or the current block start, -1 if the
            test audio device is not streaming. */
        std::int64_t referenceSample = -1;
    };

    /** Queues `events` (all or none). With `relativeToNow`, each sampleTime is an offset from the start of the
        device's current block. Fails if an event is not a valid short MIDI message, if relativeToNow is set and the
        device is not streaming, or if the FIFO is full. `port` (T-190): the name of the input, by default the
        test MIDI input. Any thread except the audio thread. */
    InjectResult inject (std::span<const TestMidiEvent> events, bool relativeToNow = false,
                         const juce::String& port = testMidiInputName);

    /** Events handed to the Tracktion device / dropped because it did not exist. Thread-safe. */
    [[nodiscard]] std::uint64_t deliveredCount() const noexcept { return delivered.load(); }
    [[nodiscard]] std::uint64_t droppedCount() const noexcept { return dropped.load(); }
    /** Events discarded because the device stream they belong to restarted or stopped before they were due (T-070).
        Thread-safe. */
    [[nodiscard]] std::uint64_t discardedCount() const noexcept { return discarded.load(); }

    /** Checks one event (size matches the status byte, data bytes < 0x80, SysEx complete); empty if valid. */
    [[nodiscard]] static std::string validate (const TestMidiEvent& event);

    // MidiPortBackend (message thread)
    [[nodiscard]] juce::StringArray inputNames() override;
    [[nodiscard]] tracktion::SettingID settingId() const override { return tracktion::SettingID::virtualmidiin; }
    [[nodiscard]] bool hasInput (const juce::String& id) override;
    [[nodiscard]] std::unique_ptr<MidiPortConnection> open (const juce::String& id,
                                                            juce::MidiInputCallback& callback) override;
    [[nodiscard]] std::unique_ptr<MidiPortConnection> listen (std::shared_ptr<tracktion::MidiInputDevice> device,
                                                              juce::MidiInputCallback& callback) override;
    [[nodiscard]] std::unique_ptr<MidiLightOutput> openLights (const juce::String& inputName) override;

    /** Test hook (T-190): plugs a further port in or out, as hardware would (Tracktion rescans its MIDI devices).
        rescan false: Tracktion has not scanned yet and still lists the port as before. */
    void setPortPresent (const juce::String& name, bool present, bool rescan = true);
    /** Test hook (T-190): the port cannot be opened by MidiControllers, as if another program had it. */
    void setPortBusy (const juce::String& name, bool busy);
    /** Test hook (T-190): the light messages MidiControllers has sent to the port. */
    [[nodiscard]] std::vector<ShortMidiMessage> sentLights (const juce::String& name) const;
    /** Test hook (T-194): `hook` runs on the delivery thread between stamping a message and handing it to Tracktion,
        where a busy machine may interrupt the thread. Set it before injecting the events. */
    void setBeforeHandOverForTesting (std::function<void()> hook)
    {
        const std::scoped_lock lock (producerMutex);
        beforeHandOver = std::move (hook);
    }

private:
    class PortConnection;
    class PortLights;

    struct TestPort
    {
        juce::String name;
        juce::String id;
        bool present = true;                         // message thread
        bool busy = false;                           // message thread
        std::vector<ShortMidiMessage> lights;        // message thread
        juce::MidiInputCallback* callback = nullptr; // guarded by callbackMutex
        bool exclusive = false;                      // guarded by callbackMutex: Tracktion gets nothing
    };

    [[nodiscard]] TestPort* findPort (const juce::String& name);
    /** Delivery thread: gives the message to the connection of the port, if any; false if Tracktion gets it too. */
    bool deliverToConnection (TestPort& port, const juce::MidiMessage& message);
    class DeliveryThread;
    void runDelivery (juce::Thread& thread);

    /** An injected event and the device stream (DeviceStreamClock epoch) it belongs to. */
    struct QueuedEvent
    {
        TestMidiEvent event;
        std::uint64_t epoch = 0;
        std::size_t port = 0; // index in ports
    };

    tracktion::Engine& engine;
    const std::shared_ptr<const DeviceStreamClock> clock;
    std::vector<TestPort> ports; // the test MIDI input first; never resized after construction
    std::mutex callbackMutex;
    juce::AbstractFifo fifo{fifoCapacity};
    std::vector<QueuedEvent> fifoStorage = std::vector<QueuedEvent> (static_cast<size_t> (fifoCapacity));
    std::mutex producerMutex;
    std::function<void()> beforeHandOver; // set before the events it applies to are queued
    std::atomic<std::uint64_t> delivered{0};
    std::atomic<std::uint64_t> dropped{0};
    std::atomic<std::uint64_t> discarded{0};
    std::unique_ptr<DeliveryThread> deliveryThread;
};

/**
    T-069 input monitor tap: a Tracktion input consumer (tracktion::InputDeviceInstance::Consumer, the hook
    Tracktion's input monitoring and visualisations use) that captures the first `capacity` samples it receives from
    an input device instance into preallocated memory. acceptInputBuffer runs on the audio thread without allocation,
    locks or I/O; once samplesCaptured() reached capacity it ignores further blocks.

    With a DeviceStreamClock it also records the stream sample of the first captured block (the device's current
    block start; assumes the device's blocks are not split by Tracktion, i.e. buffer size <= Tracktion's maximum
    block size).
*/
class InputTap final : public tracktion::InputDeviceInstance::Consumer
{
public:
    InputTap (int numChannels, int capacitySamples, std::shared_ptr<const DeviceStreamClock> clock = nullptr);

    void acceptInputBuffer (choc::buffer::ChannelArrayView<float> block) override;

    /** Samples captured so far (acquire: the captured samples up to this count are visible). */
    [[nodiscard]] int samplesCaptured() const noexcept { return captured.load (std::memory_order_acquire); }
    /** Channels of the first captured block (0 before it). */
    [[nodiscard]] int channelsSeen() const noexcept { return channels.load (std::memory_order_acquire); }
    /** Stream sample of the first captured sample, -1 if unknown (no clock) or nothing captured yet. */
    [[nodiscard]] std::int64_t firstStreamSample() const noexcept
    {
        return firstSample.load (std::memory_order_acquire);
    }
    /** The captured samples; read only the first samplesCaptured() after checking it. */
    [[nodiscard]] const juce::AudioBuffer<float>& buffer() const noexcept { return samples; }

private:
    const std::shared_ptr<const DeviceStreamClock> clock;
    juce::AudioBuffer<float> samples;
    std::atomic<int> captured{0};
    std::atomic<int> channels{0};
    std::atomic<std::int64_t> firstSample{-1};
};

/**
    The T-069 test devices of an engine started with `vibe-engine --test-devices` (EngineHost, AudioDeviceMode::test):
    the shared input signal and stream clock of the test audio device type ("Vibe Test") and the virtual MIDI input.
    Owned by the EngineHost; message thread.
*/
class TestDevices final
{
public:
    /** `midiPorts` (T-190): names of further virtual MIDI inputs. */
    TestDevices (tracktion::Engine& engine, std::shared_ptr<const TestAudioInput> input,
                 const juce::StringArray& midiPorts = {});
    ~TestDevices();

    TestDevices (const TestDevices&) = delete;
    TestDevices& operator= (const TestDevices&) = delete;

    /** Adds the audio callback that measures DeviceStreamClock::tracktionOffset() and marks each block processed
        (DeviceStreamClock::markProcessed, needed by the test MIDI input to deliver) to Tracktion's
        juce::AudioDeviceManager. Call after tracktion::DeviceManager::initialise(), so that it runs after Tracktion's
        own callback in every block (JUCE calls the first-added callback first). detach() before the engine goes. */
    void attach (tracktion::DeviceManager& deviceManager);
    void detach();

    [[nodiscard]] const TestAudioInput& audioInput() const noexcept { return *input; }
    [[nodiscard]] const std::shared_ptr<DeviceStreamClock>& clock() const noexcept { return streamClock; }
    [[nodiscard]] TestMidiInput& midiInput() noexcept { return midi; }

    /** Options of the test audio device type (shares this input, clock and open-failure count). */
    [[nodiscard]] RealtimeDeviceOptions deviceOptions() const;

    /** Test hook (T-070): the next `count` opens of the test audio device fail (count < 0: every open fails until
        failNextOpens (0)), so tests can check how a failed device switch is handled. */
    void failNextOpens (int count) noexcept { openFailures->store (count); }

    /** Test hook (T-073): the latency the test audio device reports and simulates (SimulatedLatency) from its next
        open on. */
    void setSimulatedLatency (int inputSamples, int outputSamples) noexcept
    {
        simulatedLatency->inputSamples.store (inputSamples);
        simulatedLatency->outputSamples.store (outputSamples);
    }

    /** Test hook (T-116): the audio thread of the test audio device wakes only on multiples of `microseconds`
        (SimulatedWakeGranularity, e.g. 15625 for Windows' default timer) from its next open on; 0 = off. */
    void setSimulatedWakeGranularity (int microseconds) noexcept
    {
        simulatedWakeGranularity->microseconds.store (microseconds);
    }

private:
    const std::shared_ptr<const TestAudioInput> input;
    const std::shared_ptr<DeviceStreamClock> streamClock = std::make_shared<DeviceStreamClock>();
    const std::shared_ptr<std::atomic<int>> openFailures = std::make_shared<std::atomic<int>> (0);
    const std::shared_ptr<SimulatedLatency> simulatedLatency = std::make_shared<SimulatedLatency>();
    const std::shared_ptr<SimulatedWakeGranularity> simulatedWakeGranularity =
        std::make_shared<SimulatedWakeGranularity>();
    TestMidiInput midi;

    class OffsetProbe;
    std::unique_ptr<OffsetProbe> probe;
    tracktion::DeviceManager* attachedTo = nullptr;
};
} // namespace vibe::audio
