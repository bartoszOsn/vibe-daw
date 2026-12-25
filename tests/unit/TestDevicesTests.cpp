// T-069: test audio and MIDI input devices (AudioDeviceMode::test, `vibe-engine --test-devices`).
// AC1 and AC2 are tested over RPC against the engine executable (tests/rpc/test_test_devices.py); the EngineHost-level
// cases here check the same at library level. AC3 (the WAV arrives unchanged at an input monitor tap) is tested here.

#include "support/AllocationCounter.h"
#include "support/GoldenCompare.h"
#include "support/TestEngine.h"
#include "vibe/EngineHost.h"
#include "vibe/audio/NullAudioDevice.h"
#include "vibe/audio/TestAudioInput.h"
#include "vibe/audio/TestDevices.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/commands/TestDeviceCommands.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <thread>
#include <vector>

using vibe::AudioDeviceMode;

namespace
{
using Clock = std::chrono::steady_clock;

/** Bit-exact sample comparison ("unchanged" samples; also avoids -Wfloat-equal). */
bool same (float a, float b) noexcept
{
    return std::bit_cast<std::uint32_t> (a) == std::bit_cast<std::uint32_t> (b);
}

double secondsSince (Clock::time_point start)
{
    return std::chrono::duration<double> (Clock::now() - start).count();
}

/** Deterministic stereo noise in (-0.9, 0.9), different in each channel; exactly representable in a float WAV. */
juce::AudioBuffer<float> noiseBuffer (int channels, int length)
{
    juce::Random random (69);
    juce::AudioBuffer<float> buffer (channels, length);
    for (int ch = 0; ch < channels; ++ch)
        for (int i = 0; i < length; ++i)
            buffer.setSample (ch, i, (random.nextFloat() * 2.0f - 1.0f) * 0.9f);
    return buffer;
}

vibe::EngineHostOptions hostOptions (const vibe::test::TempDir& settings, AudioDeviceMode mode,
                                     const juce::File& inputFile = {})
{
    vibe::EngineHostOptions options;
    options.applicationName = "VibeDAWTests";
    options.settingsDirectory = settings.path();
    options.audioDevice = mode;
    options.testAudioInputFile = inputFile;
    return options;
}

/** Counts Tracktion DeviceManager change messages (one per MIDI or wave device-list update, which rebuilds every
    playback context and its input instances); see NullAudioDeviceTests.cpp. */
class DeviceListUpdates final : public juce::ChangeListener
{
public:
    explicit DeviceListUpdates (tracktion::DeviceManager& deviceManagerToWatch)
        : deviceManager (deviceManagerToWatch)
    {
        deviceManager.addChangeListener (this);
    }

    ~DeviceListUpdates() override { deviceManager.removeChangeListener (this); }

    DeviceListUpdates (const DeviceListUpdates&) = delete;
    DeviceListUpdates& operator= (const DeviceListUpdates&) = delete;

    void changeListenerCallback (juce::ChangeBroadcaster*) override { ++count; }

    [[nodiscard]] int get() const noexcept { return count; }

    /** Runs the message loop until no update arrived during `quietSlices` consecutive 10 ms slices. */
    bool waitUntilSettled (int quietSlices = 30, double timeoutSeconds = 20.0)
    {
        const auto start = Clock::now();
        int quiet = 0;
        while (quiet < quietSlices)
        {
            if (secondsSince (start) > timeoutSeconds)
                return false;
            const auto before = count;
            vibe::test::pumpMessageLoop (10);
            quiet = count == before ? quiet + 1 : 0;
        }
        return true;
    }

private:
    tracktion::DeviceManager& deviceManager;
    int count = 0;
};

std::vector<std::string> deviceTypeNames (vibe::EngineHost& host)
{
    std::vector<std::string> names;
    for (auto* type : host.engine().getDeviceManager().deviceManager.getAvailableDeviceTypes())
        names.push_back (type->getTypeName().toStdString());
    return names;
}

std::shared_ptr<tracktion::MidiInputDevice> testMidiDevice (vibe::EngineHost& host)
{
    for (auto& device : host.engine().getDeviceManager().getMidiInDevices())
        if (device != nullptr && device->getDeviceID() == vibe::audio::testMidiInputDeviceId())
            return device;
    return nullptr;
}

bool contains (const std::vector<std::string>& names, const std::string& name)
{
    return std::find (names.begin(), names.end(), name) != names.end();
}

/** Collects MIDI messages (with Tracktion's stream-time timestamps) from an input device instance. */
class MidiCollector final : public tracktion::InputDeviceInstance::Consumer
{
public:
    void handleIncomingMidiMessage (const juce::MidiMessage& message, tracktion::MPESourceID) override
    {
        const std::scoped_lock lock (mutex);
        messages.push_back (message);
    }

    std::vector<juce::MidiMessage> get()
    {
        const std::scoped_lock lock (mutex);
        return messages;
    }

private:
    std::mutex mutex;
    std::vector<juce::MidiMessage> messages;
};
} // namespace

TEST_CASE ("T-069 test audio input loads a WAV and plays it in a loop from stream sample 0", "[audio][testdevices]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    const vibe::test::TempDir files;

    SECTION ("stereo file: one channel each, looping, samples unchanged")
    {
        const auto source = noiseBuffer (2, 1000);
        const auto file = files.file ("stereo.wav");
        REQUIRE (vibe::test::writeWav (file, source, 44100.0, 32));

        std::string error;
        const auto input = vibe::audio::TestAudioInput::load (file, error);
        INFO (error);
        REQUIRE (input != nullptr);
        CHECK (input->fileChannels() == 2);
        CHECK (std::abs (input->fileSampleRate() - 44100.0) < 1.0e-9);
        CHECK (input->lengthSamples() == 1000);

        juce::AudioBuffer<float> out (2, 700);
        int mismatches = 0;
        for (const std::int64_t start : {std::int64_t{0}, std::int64_t{650}, std::int64_t{123456789}})
        {
            {
                const vibe::test::ScopedAllocationCount allocations;
                input->read (start, out.getArrayOfWritePointers(), 2, out.getNumSamples());
                CHECK (allocations.count() == 0); // audio-thread path
            }
            for (int ch = 0; ch < 2; ++ch)
                for (int i = 0; i < out.getNumSamples(); ++i)
                    if (!same (out.getSample (ch, i), source.getSample (ch, static_cast<int> ((start + i) % 1000))))
                        ++mismatches;
        }
        CHECK (mismatches == 0);
    }

    SECTION ("mono file feeds both inputs")
    {
        const auto source = noiseBuffer (1, 300);
        const auto file = files.file ("mono.wav");
        REQUIRE (vibe::test::writeWav (file, source, 48000.0, 32));

        std::string error;
        const auto input = vibe::audio::TestAudioInput::load (file, error);
        REQUIRE (input != nullptr);
        CHECK (input->fileChannels() == 1);

        juce::AudioBuffer<float> out (2, 300);
        input->read (0, out.getArrayOfWritePointers(), 2, 300);
        int mismatches = 0;
        for (int i = 0; i < 300; ++i)
            if (!same (out.getSample (0, i), source.getSample (0, i)) ||
                !same (out.getSample (1, i), source.getSample (0, i)))
                ++mismatches;
        CHECK (mismatches == 0);
    }

    SECTION ("silent input and unreadable files")
    {
        juce::AudioBuffer<float> out (2, 64);
        for (int ch = 0; ch < 2; ++ch)
            juce::FloatVectorOperations::fill (out.getWritePointer (ch), 1.0f, 64);
        vibe::audio::TestAudioInput::silent()->read (5, out.getArrayOfWritePointers(), 2, 64);
        CHECK (same (out.getMagnitude (0, 64), 0.0f));

        std::string error;
        CHECK (vibe::audio::TestAudioInput::load (files.file ("missing.wav"), error) == nullptr);
        CHECK_FALSE (error.empty());

        const auto notAudio = files.file ("text.wav");
        REQUIRE (notAudio.replaceWithText ("not a wav"));
        CHECK (vibe::audio::TestAudioInput::load (notAudio, error) == nullptr);
        CHECK_FALSE (error.empty());
    }
}

TEST_CASE ("T-069 test device delivers its inputs and stream clock to a callback", "[audio][realtime][testdevices]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    const vibe::test::TempDir files;
    const auto source = noiseBuffer (2, 777);
    const auto file = files.file ("input.wav");
    REQUIRE (vibe::test::writeWav (file, source, 48000.0, 32));
    std::string error;
    auto input = vibe::audio::TestAudioInput::load (file, error);
    REQUIRE (input != nullptr);
    auto clock = std::make_shared<vibe::audio::DeviceStreamClock>();

    vibe::audio::NullRealtimeAudioIODeviceType type (vibe::audio::RealtimeDeviceOptions::testDevice (input, clock));
    CHECK (type.getTypeName() == vibe::audio::testDeviceTypeName);
    CHECK (type.getDeviceNames (true) == juce::StringArray{vibe::audio::testDeviceName});
    CHECK (type.getDeviceNames (false) == juce::StringArray{vibe::audio::testDeviceName});
    std::unique_ptr<juce::AudioIODevice> device (
        type.createDevice (vibe::audio::testDeviceName, vibe::audio::testDeviceName));
    REQUIRE (device != nullptr);
    CHECK (device->getInputChannelNames() == juce::StringArray{"Test In 1", "Test In 2"});

    // The plain null device still has no inputs.
    vibe::audio::NullRealtimeAudioIODeviceType nullType;
    CHECK (nullType.getDeviceNames (true).isEmpty());
    CHECK (nullType.createDevice (vibe::audio::nullDeviceName, vibe::audio::nullDeviceName) == nullptr);

    /** Captures the first blocks of input (preallocated) and the clock's block start at each callback. */
    struct Capture final : juce::AudioIODeviceCallback
    {
        explicit Capture (std::shared_ptr<vibe::audio::DeviceStreamClock> c)
            : clock (std::move (c))
        {
        }

        void audioDeviceIOCallbackWithContext (const float* const* inputs, int numInputs, float* const*, int,
                                               int numSamples, const juce::AudioIODeviceCallbackContext&) override
        {
            const auto done = captured.load();
            if (done + numSamples > data.getNumSamples())
                return;
            if (numInputs != 2)
                badInputs.store (true);
            const auto snapshot = clock->read();
            if (!snapshot.has_value() || snapshot->blockStartSample != done || snapshot->blockSamples != numSamples)
                badClock.store (true);
            for (int ch = 0; ch < std::min (numInputs, 2); ++ch)
                juce::FloatVectorOperations::copy (data.getWritePointer (ch, done), inputs[ch], numSamples);
            captured.store (done + numSamples);
        }
        void audioDeviceAboutToStart (juce::AudioIODevice*) override {}
        void audioDeviceStopped() override {}

        std::shared_ptr<vibe::audio::DeviceStreamClock> clock;
        juce::AudioBuffer<float> data{2, 256 * 20};
        std::atomic<int> captured{0};
        std::atomic<bool> badInputs{false};
        std::atomic<bool> badClock{false};
    };

    juce::BigInteger channels;
    channels.setRange (0, 2, true);

    for (int round = 0; round < 2; ++round) // the stream (and the file) restart at sample 0 with every start()
    {
        CAPTURE (round);
        Capture capture (clock);
        REQUIRE (device->open (channels, channels, 48000.0, 256).isEmpty());
        CHECK (device->getActiveInputChannels().countNumberOfSetBits() == 2);
        CHECK_FALSE (clock->read().has_value());
        device->start (&capture);

        const auto start = Clock::now();
        while (capture.captured.load() < capture.data.getNumSamples() && secondsSince (start) < 10.0)
            std::this_thread::sleep_for (std::chrono::milliseconds (5));
        device->close();
        CHECK_FALSE (clock->read().has_value());

        REQUIRE (capture.captured.load() == capture.data.getNumSamples());
        CHECK_FALSE (capture.badInputs.load());
        CHECK_FALSE (capture.badClock.load());
        int mismatches = 0;
        for (int ch = 0; ch < 2; ++ch)
            for (int i = 0; i < capture.data.getNumSamples(); ++i)
                if (!same (capture.data.getSample (ch, i), source.getSample (ch, i % 777)))
                    ++mismatches;
        CHECK (mismatches == 0);
    }
}

TEST_CASE ("T-069 AC1 AC2 EngineHost creates the test devices only in AudioDeviceMode::test",
           "[audio][realtime][testdevices]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    const vibe::test::TempDir settings;

    {
        vibe::EngineHost host (hostOptions (settings, AudioDeviceMode::test));
        REQUIRE (host.audioDeviceError().empty());
        CHECK (host.audioDeviceMode() == AudioDeviceMode::test);
        REQUIRE (host.testDevices() != nullptr);
        CHECK (contains (deviceTypeNames (host), vibe::audio::testDeviceTypeName));
        CHECK (contains (deviceTypeNames (host), vibe::audio::nullDeviceTypeName));

        auto* device = host.engine().getDeviceManager().deviceManager.getCurrentAudioDevice();
        REQUIRE (device != nullptr);
        CHECK (device->getTypeName() == vibe::audio::testDeviceTypeName);
        CHECK (device->getActiveInputChannels().countNumberOfSetBits() == 2);

        DeviceListUpdates updates (host.engine().getDeviceManager());
        REQUIRE (updates.waitUntilSettled());
        CHECK (testMidiDevice (host) != nullptr);
        CHECK (host.engine().getDeviceManager().getNumWaveInDevices() > 0);
    }

    SECTION ("a later engine without test devices has neither device, even with the same settings folder")
    {
        vibe::EngineHost host (hostOptions (settings, AudioDeviceMode::nullRealtime));
        REQUIRE (host.audioDeviceError().empty());
        CHECK (host.testDevices() == nullptr);
        CHECK_FALSE (contains (deviceTypeNames (host), vibe::audio::testDeviceTypeName));
        DeviceListUpdates updates (host.engine().getDeviceManager());
        REQUIRE (updates.waitUntilSettled());
        CHECK (testMidiDevice (host) == nullptr);
        CHECK (host.engine().getDeviceManager().getNumWaveInDevices() == 0);
    }

    SECTION ("a leftover registration (crashed test run) is removed by an engine without test devices")
    {
        {
            vibe::EngineHost leftover (hostOptions (settings, AudioDeviceMode::none));
            CHECK (vibe::audio::setTestMidiInputRegistered (leftover.engine(), true));
        }
        vibe::EngineHost host (hostOptions (settings, AudioDeviceMode::nullRealtime));
        DeviceListUpdates updates (host.engine().getDeviceManager());
        REQUIRE (updates.waitUntilSettled());
        CHECK (testMidiDevice (host) == nullptr);
    }
}

TEST_CASE ("T-069 AC2 a stored Vibe Test device setup is ignored without test devices",
           "[audio][realtime][testdevices]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    const vibe::test::TempDir settings;

    const auto storedType = [] (vibe::EngineHost& host)
    {
        const auto xml = host.engine().getPropertyStorage().getXmlProperty (tracktion::SettingID::audio_device_setup);
        return xml != nullptr ? xml->getStringAttribute ("deviceType").toStdString() : std::string();
    };
    const auto storeSetup = [] (vibe::EngineHost& host, const char* type)
    {
        juce::XmlElement xml ("DEVICESETUP");
        xml.setAttribute ("deviceType", type);
        xml.setAttribute ("audioOutputDeviceName", vibe::audio::testDeviceName);
        host.engine().getPropertyStorage().setXmlProperty (tracktion::SettingID::audio_device_setup, xml);
    };

    SECTION ("the helper removes only a Vibe Test setup")
    {
        vibe::EngineHost host (hostOptions (settings, AudioDeviceMode::none));
        CHECK_FALSE (vibe::audio::discardStoredTestDeviceSetup (host.engine())); // nothing stored
        storeSetup (host, vibe::audio::nullDeviceTypeName);
        CHECK_FALSE (vibe::audio::discardStoredTestDeviceSetup (host.engine()));
        CHECK (storedType (host) == vibe::audio::nullDeviceTypeName);
        storeSetup (host, vibe::audio::testDeviceTypeName);
        CHECK (vibe::audio::discardStoredTestDeviceSetup (host.engine()));
        CHECK (storedType (host).empty());
    }

    SECTION ("an engine without test devices drops the setup before it opens a device")
    {
        {
            vibe::EngineHost leftover (hostOptions (settings, AudioDeviceMode::none));
            storeSetup (leftover, vibe::audio::testDeviceTypeName);
        }
        vibe::EngineHost host (hostOptions (settings, AudioDeviceMode::none));
        CHECK (storedType (host).empty());
    }

    SECTION ("after a real test-device run the next null engine opens the null device")
    {
        {
            vibe::EngineHost testRun (hostOptions (settings, AudioDeviceMode::test));
            REQUIRE (testRun.audioDeviceError().empty());
            testRun.engine().getDeviceManager().saveSettings();
            REQUIRE (storedType (testRun) == vibe::audio::testDeviceTypeName);
        }
        vibe::EngineHost host (hostOptions (settings, AudioDeviceMode::nullRealtime));
        REQUIRE (host.audioDeviceError().empty());
        auto* device = host.engine().getDeviceManager().deviceManager.getCurrentAudioDevice();
        REQUIRE (device != nullptr);
        CHECK (device->getTypeName() == vibe::audio::nullDeviceTypeName);
        CHECK (storedType (host) != vibe::audio::testDeviceTypeName);
    }
}

TEST_CASE ("T-069 AC3 the test audio input delivers the WAV samples unchanged to an input monitor tap",
           "[audio][realtime][testdevices]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    const vibe::test::TempDir settings;
    const vibe::test::TempDir files;

    // Shorter than the capture, so the loop is checked too.
    const auto source = noiseBuffer (2, 12001);
    const auto file = files.file ("input.wav");
    REQUIRE (vibe::test::writeWav (file, source, 48000.0, 32));

    vibe::EngineHost host (hostOptions (settings, AudioDeviceMode::test, file));
    INFO (host.audioDeviceError());
    REQUIRE (host.audioDeviceError().empty());
    REQUIRE (host.testDevices() != nullptr);
    CHECK (host.testDevices()->audioInput().lengthSamples() == 12001);

    auto& deviceManager = host.engine().getDeviceManager();
    DeviceListUpdates updates (deviceManager);
    constexpr int captureSamples = 48000; // 1 s

    auto edit = tracktion::Edit::createSingleTrackEdit (host.engine());
    auto& transport = edit->getTransport();

    bool measured = false;
    for (int attempt = 1; attempt <= 3 && !measured; ++attempt)
    {
        CAPTURE (attempt);
        transport.ensureContextAllocated();
        REQUIRE (updates.waitUntilSettled (50));
        const auto updatesBefore = updates.get();
        auto* context = transport.getCurrentPlaybackContext();
        REQUIRE (context != nullptr);

        // One tap per Tracktion audio input (mono inputs or a stereo pair, depending on Tracktion's settings).
        struct Tapped
        {
            tracktion::WaveInputDevice* device;
            std::unique_ptr<vibe::audio::InputTap> tap;
        };
        std::vector<Tapped> tapped;
        juce::BigInteger channelsCovered;
        for (auto* waveInput : deviceManager.getWaveInputDevices())
        {
            auto* instance = context->getInputFor (waveInput);
            REQUIRE (instance != nullptr);
            auto tap = std::make_unique<vibe::audio::InputTap> (waveInput->getChannelSet().size(), captureSamples,
                                                                host.testDevices()->clock());
            instance->addConsumer (tap.get());
            for (const auto& ci : waveInput->getChannels())
                channelsCovered.setBit (ci.indexInDevice);
            tapped.push_back ({waveInput, std::move (tap)});
        }
        REQUIRE (channelsCovered.countNumberOfSetBits() == 2);

        // Tracktion skips a block (no consumer call) when its CPU-overload guard trips; the probe then measures a
        // different stream offset. A capture with such a gap is retried instead of being compared.
        const auto offsetBefore = host.testDevices()->clock()->tracktionOffset();
        const auto start = Clock::now();
        const auto allFull = [&]
        {
            return std::all_of (tapped.begin(), tapped.end(),
                                [] (const Tapped& t) { return t.tap->samplesCaptured() == captureSamples; });
        };
        while (!allFull() && updates.get() == updatesBefore && secondsSince (start) < 15.0)
            vibe::test::pumpMessageLoop (20);

        if (updates.get() != updatesBefore)
        {
            // The device lists were rebuilt: the instances (and our consumers with them) are gone; retry.
            std::cout << "T-069 AC3 attempt " << attempt << ": device lists changed during capture, retrying"
                      << std::endl;
            continue;
        }

        for (auto& t : tapped)
            if (auto* instance = context->getInputFor (t.device))
                instance->removeConsumer (t.tap.get());

        REQUIRE (allFull());

        if (const auto offsetAfter = host.testDevices()->clock()->tracktionOffset(); offsetAfter != offsetBefore)
        {
            std::cout << "T-069 AC3 attempt " << attempt << ": Tracktion skipped a block during capture (offset "
                      << offsetBefore << " -> " << offsetAfter << "), retrying" << std::endl;
            continue;
        }
        measured = true;

        for (const auto& t : tapped)
        {
            CAPTURE (t.device->getName());
            const auto first = t.tap->firstStreamSample();
            REQUIRE (first >= 0);
            REQUIRE (t.tap->channelsSeen() == t.device->getChannelSet().size());

            for (const auto& ci : t.device->getChannels())
            {
                const auto tapChannel = t.device->getChannelSet().getChannelIndexForType (ci.channel);
                CAPTURE (ci.indexInDevice, tapChannel);
                int mismatches = 0;
                for (int i = 0; i < captureSamples; ++i)
                {
                    // The samples written to the WAV file, looped from device stream sample 0.
                    const auto expected =
                        source.getSample (ci.indexInDevice, static_cast<int> ((first + i) % source.getNumSamples()));
                    if (!same (t.tap->buffer().getSample (tapChannel, i), expected))
                        ++mismatches;
                }
                CHECK (mismatches == 0); // bit-exact: the WAV samples arrive unchanged
            }
        }
    }
    CHECK (measured);
    edit.reset();
}

TEST_CASE ("T-069 input monitor tap captures without allocating", "[audio][testdevices]")
{
    auto clock = std::make_shared<vibe::audio::DeviceStreamClock>();
    clock->start (48000.0);
    clock->publish (512, 64, 1000.0);
    vibe::audio::InputTap tap (2, 100, clock);

    juce::AudioBuffer<float> block = noiseBuffer (2, 64);
    const auto view = choc::buffer::createChannelArrayView (block.getArrayOfWritePointers(), 2u, 64u);
    {
        const vibe::test::ScopedAllocationCount allocations;
        tap.acceptInputBuffer (view);
        tap.acceptInputBuffer (view);
        tap.acceptInputBuffer (view); // full: ignored
        CHECK (allocations.count() == 0);
    }
    CHECK (tap.samplesCaptured() == 100);
    CHECK (tap.firstStreamSample() == 512);
    CHECK (same (tap.buffer().getSample (1, 70), block.getSample (1, 6)));
}

TEST_CASE ("T-069 injected MIDI events reach the test MIDI input stamped with their stream time",
           "[audio][realtime][testdevices]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    const vibe::test::TempDir settings;
    vibe::EngineHost host (hostOptions (settings, AudioDeviceMode::test));
    REQUIRE (host.audioDeviceError().empty());
    auto* test = host.testDevices();
    REQUIRE (test != nullptr);

    SECTION ("invalid events are rejected")
    {
        vibe::audio::TestMidiEvent dataByteFirst{0, {0x40, 0x40, 0x40}, 3};
        CHECK_FALSE (test->midiInput().inject (std::span (&dataByteFirst, 1)).error.empty());
        vibe::audio::TestMidiEvent shortNoteOn{0, {0x90, 60, 0}, 2};
        CHECK_FALSE (vibe::audio::TestMidiInput::validate (shortNoteOn).empty());
        vibe::audio::TestMidiEvent sysEx{0, {0xF0, 1, 0}, 1};
        CHECK_FALSE (vibe::audio::TestMidiInput::validate (sysEx).empty());
        vibe::audio::TestMidiEvent programChange{0, {0xC3, 5, 0}, 2};
        CHECK (vibe::audio::TestMidiInput::validate (programChange).empty());
    }

    SECTION ("timestamps")
    {
        // T-194: also when the delivery thread is interrupted for more than a block (256 samples = 5.3 ms) just before
        // it hands a message over, as happens on a busy machine.
        const auto interruptionMs = GENERATE (0, 8);
        CAPTURE (interruptionMs);
        if (interruptionMs > 0)
            test->midiInput().setBeforeHandOverForTesting (
                [interruptionMs] { std::this_thread::sleep_for (std::chrono::milliseconds (interruptionMs)); });

        auto& deviceManager = host.engine().getDeviceManager();
        DeviceListUpdates updates (deviceManager);
        auto edit = tracktion::Edit::createSingleTrackEdit (host.engine());
        edit->getTransport().ensureContextAllocated();
        REQUIRE (updates.waitUntilSettled (50));

        const auto device = testMidiDevice (host);
        REQUIRE (device != nullptr);
        auto* context = edit->getTransport().getCurrentPlaybackContext();
        REQUIRE (context != nullptr);
        auto* instance = context->getInputFor (device.get());
        REQUIRE (instance != nullptr);
        MidiCollector collector;
        instance->addConsumer (&collector);

        const auto now = test->clock()->read();
        REQUIRE (now.has_value());
        const double sampleRate = now->sampleRate;

        // 20 note-ons/offs over ~0.5 s at odd offsets, plus one already in the past, injected out of order in two
        // calls (one absolute, one relative to the current block).
        std::vector<vibe::audio::TestMidiEvent> absolute;
        std::vector<std::int64_t> expectedTimes;
        for (int k = 9; k >= 0; --k)
        {
            const auto t = now->blockStartSample + 4800 + 2400 * k + 37 * k;
            absolute.push_back ({t, {0x90, static_cast<std::uint8_t> (60 + k), 100}, 3});
            absolute.push_back ({t + 1000, {0x80, static_cast<std::uint8_t> (60 + k), 0}, 3});
            expectedTimes.push_back (t);
            expectedTimes.push_back (t + 1000);
        }
        absolute.push_back ({now->blockStartSample - 100, {0xB0, 1, 64}, 3}); // in the past: delivered at once
        expectedTimes.push_back (now->blockStartSample - 100);
        REQUIRE (test->midiInput().inject (absolute).error.empty());

        const std::vector<vibe::audio::TestMidiEvent> relative{{3000, {0x91, 72, 90}, 3}};
        const auto relativeResult = test->midiInput().inject (relative, true);
        REQUIRE (relativeResult.error.empty());
        REQUIRE (relativeResult.referenceSample >= now->blockStartSample);
        expectedTimes.push_back (relativeResult.referenceSample + 3000);

        const auto start = Clock::now();
        while (collector.get().size() < expectedTimes.size() && secondsSince (start) < 10.0)
            vibe::test::pumpMessageLoop (20);
        instance->removeConsumer (&collector);

        const auto messages = collector.get();
        REQUIRE (messages.size() == expectedTimes.size());
        CHECK (test->midiInput().deliveredCount() == expectedTimes.size());
        CHECK (test->midiInput().droppedCount() == 0);

        std::sort (expectedTimes.begin(), expectedTimes.end());
        // Tracktion stamps messages with its stream time, which lags the device's stream by the clock's offset.
        const auto offset = test->clock()->tracktionOffset();
        CAPTURE (offset);
        std::vector<double> errorsSamples;
        for (size_t i = 0; i < messages.size(); ++i)
        {
            // Delivered in time order: the past event first, then by sampleTime.
            const auto streamSamples = messages[i].getTimeStamp() * sampleRate;
            errorsSamples.push_back (std::abs (streamSamples - static_cast<double> (expectedTimes[i] - offset)));
        }
        CHECK (messages.front().isController());
        CHECK (messages.back().isNoteOff());

        auto sorted = errorsSamples;
        std::sort (sorted.begin(), sorted.end());
        const auto median = sorted[sorted.size() / 2];
        const auto maximum = sorted.back();
        std::cout << "T-069 MIDI timestamp error (Tracktion stream offset " << offset << " samples): median " << median
                  << " samples, max " << maximum << " samples (" << maximum * 1000.0 / sampleRate << " ms)"
                  << std::endl;
        // Deterministic: each message carries exactly the stream time of its sample, independent of when the
        // delivery thread ran or how the blocks were paced (only floating-point rounding remains), as recording
        // (T-073/T-074) needs.
        CHECK (median <= 0.001);
        CHECK (maximum <= 0.001);
        edit.reset();
    }
}

TEST_CASE ("T-069 test.getDevices and test.injectMidi commands", "[audio][realtime][testdevices]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    const vibe::test::TempDir settings;

    SECTION ("with test devices")
    {
        vibe::EngineHost host (hostOptions (settings, AudioDeviceMode::test));
        vibe::commands::CommandDispatcher dispatcher (host.engine());
        vibe::commands::registerTestDeviceCommands (dispatcher, host);
        REQUIRE (dispatcher.hasHandler ("test.injectMidi"));
        DeviceListUpdates updates (host.engine().getDeviceManager());
        REQUIRE (updates.waitUntilSettled());

        const auto devices = dispatcher.dispatch ("test.getDevices");
        INFO (devices.toJson().dump());
        REQUIRE (devices.ok());
        CHECK (devices.value().at ("testDevices") == true);
        CHECK (devices.value().at ("audioDevice").at ("type") == vibe::audio::testDeviceTypeName);
        CHECK (devices.value().at ("audioDevice").at ("activeInputChannels").size() == 2);
        CHECK (devices.value().at ("streamSample").get<std::int64_t>() >= 0);

        const auto injected = dispatcher.dispatch (
            "test.injectMidi", {{"events", {{{"sampleTime", 100}, {"bytes", {144, 60, 100}}}}}, {"relative", true}});
        INFO (injected.toJson().dump());
        CHECK (injected.ok());

        const auto bad =
            dispatcher.dispatch ("test.injectMidi", {{"events", {{{"sampleTime", 0}, {"bytes", {144, 60}}}}}});
        REQUIRE_FALSE (bad.ok());
        CHECK (bad.toJson().dump().find ("invalid_params") != std::string::npos);
    }

    SECTION ("without test devices")
    {
        vibe::EngineHost host (hostOptions (settings, AudioDeviceMode::nullRealtime));
        vibe::commands::CommandDispatcher dispatcher (host.engine());
        vibe::commands::registerTestDeviceCommands (dispatcher, host);
        CHECK_FALSE (dispatcher.hasHandler ("test.injectMidi"));
        const auto devices = dispatcher.dispatch ("test.getDevices");
        REQUIRE (devices.ok());
        CHECK (devices.value().at ("testDevices") == false);
        CHECK (devices.value().at ("audioDevice").at ("inputChannels").empty());
        CHECK (devices.value().at ("audioInputs").empty());
        CHECK_FALSE (devices.value().contains ("streamSample"));
    }
}
