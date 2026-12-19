// T-090: real-time null audio device. These tests measure wall-clock time with std::chrono::steady_clock.
// Each one first lets the device run for a short warm-up (thread start, Tracktion's asynchronous
// prepareToStart) that is excluded from the measurement; tolerances are the ±3 % of the acceptance criteria.

#include "support/TestEngine.h"
#include "vibe/EngineHost.h"
#include "vibe/audio/NullAudioDevice.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <memory>
#include <sstream>
#include <thread>

namespace
{
using Clock = std::chrono::steady_clock;

double secondsBetween (Clock::time_point a, Clock::time_point b)
{
    return std::chrono::duration<double> (b - a).count();
}

bool sameRate (double a, double b)
{
    return std::abs (a - b) < 1.0e-6;
}

/** Counts callbacks and samples; checks the block size the device delivers. */
class CountingCallback final : public juce::AudioIODeviceCallback
{
public:
    void audioDeviceIOCallbackWithContext (const float* const*, int, float* const* outputs, int numOutputs,
                                           int numSamples, const juce::AudioIODeviceCallbackContext&) override
    {
        for (int i = 0; i < numOutputs; ++i)
            if (outputs[i] == nullptr)
                badOutputPointers.store (true);

        lastNumSamples.store (numSamples);
        lastNumOutputs.store (numOutputs);
        callbacks.fetch_add (1);
    }

    void audioDeviceAboutToStart (juce::AudioIODevice* device) override
    {
        startedWithRate.store (device->getCurrentSampleRate());
        aboutToStartCalls.fetch_add (1);
    }

    void audioDeviceStopped() override { stoppedCalls.fetch_add (1); }

    std::atomic<std::uint64_t> callbacks{0};
    std::atomic<int> lastNumSamples{0};
    std::atomic<int> lastNumOutputs{0};
    std::atomic<bool> badOutputPointers{false};
    std::atomic<double> startedWithRate{0.0};
    std::atomic<int> aboutToStartCalls{0};
    std::atomic<int> stoppedCalls{0};
};

std::unique_ptr<juce::AudioIODevice> createNullDevice()
{
    vibe::audio::NullRealtimeAudioIODeviceType type;
    type.scanForDevices();
    REQUIRE (type.getDeviceNames().size() == 1);
    return std::unique_ptr<juce::AudioIODevice> (type.createDevice (vibe::audio::nullDeviceName, {}));
}

juce::BigInteger stereo()
{
    juce::BigInteger channels;
    channels.setRange (0, 2, true);
    return channels;
}

/** Runs the message loop until `seconds` of wall-clock time have passed since `from`. */
void pumpUntil (Clock::time_point from, double seconds)
{
    while (secondsBetween (from, Clock::now()) < seconds)
        vibe::test::pumpMessageLoop (10);
}

/** Counts Tracktion DeviceManager change messages. The DeviceManager sends one after every MIDI or wave
    device-list update, and each such update releases and rebuilds all playback contexts, which stops their
    play heads (EditPlaybackContext::clearNodes), so a playing transport stops on its next timer tick. */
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

    /** Runs the message loop until no device-list update has arrived during `quietSlices` consecutive
        10 ms dispatch slices, or `timeoutSeconds` have passed. Slices, not wall-clock time: a slow MIDI scan
        (CoreMIDI on CI took 0.6 s) blocks the message thread inside one slice, and its change message (and a
        chained rescan, e.g. checkDefaultDevicesAreValid -> setDefaultMidiInDevice) arrives in the next one.
        Returns false on timeout. */
    bool waitUntilSettled (int quietSlices, double timeoutSeconds)
    {
        const auto start = Clock::now();
        int quiet = 0;

        while (quiet < quietSlices)
        {
            if (secondsBetween (start, Clock::now()) > timeoutSeconds)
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
} // namespace

TEST_CASE ("T-090 AC2 callback count x buffer size over 3 s equals 3 s x sample rate +-3%", "[audio][realtime]")
{
    const auto sampleRate = GENERATE (44100.0, 48000.0);
    constexpr int bufferSize = 256;
    CAPTURE (sampleRate);

    const juce::ScopedJuceInitialiser_GUI juceInit;
    auto device = createNullDevice();
    REQUIRE (device != nullptr);
    REQUIRE (device->open ({}, stereo(), sampleRate, bufferSize).isEmpty());
    CHECK (sameRate (device->getCurrentSampleRate(), sampleRate));
    CHECK (device->getCurrentBufferSizeSamples() == bufferSize);

    CountingCallback callback;
    device->start (&callback);
    CHECK (sameRate (callback.startedWithRate.load(), sampleRate));

    std::this_thread::sleep_for (std::chrono::milliseconds (200)); // warm-up, not measured

    const auto t0 = Clock::now();
    const auto c0 = callback.callbacks.load();
    std::this_thread::sleep_for (std::chrono::seconds (3));
    const auto c1 = callback.callbacks.load();
    const auto t1 = Clock::now();

    device->close();

    const auto elapsed = secondsBetween (t0, t1);
    const auto producedSamples = static_cast<double> (c1 - c0) * bufferSize;
    const auto expectedSamples = 3.0 * sampleRate;
    auto* nullDevice = vibe::audio::asNullRealtimeDevice (device.get());
    REQUIRE (nullDevice != nullptr);
    std::ostringstream measurement;
    measurement << "elapsed " << elapsed << " s, callbacks " << (c1 - c0) << ", produced " << producedSamples
                << " samples, overruns " << nullDevice->getOverrunCount() << ", resyncs "
                << nullDevice->getResyncCount() << ", realtime " << nullDevice->hasRealtimePriority();
    INFO (measurement.str());
    std::cout << "T-090 measurement: " << measurement.str() << std::endl;

    CHECK (std::abs (elapsed - 3.0) < 0.03 * 3.0); // the measurement window itself is ~3 s
    CHECK (std::abs (producedSamples - expectedSamples) <= 0.03 * expectedSamples);
    CHECK (callback.lastNumSamples.load() == bufferSize);
    CHECK (callback.lastNumOutputs.load() == 2);
    CHECK_FALSE (callback.badOutputPointers.load());
    CHECK (nullDevice->getCallbackCount() >= c1);
}

TEST_CASE ("T-090 AC3 closing the device joins its thread within 500 ms and it can be reopened", "[audio][realtime]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    auto device = createNullDevice();
    REQUIRE (device != nullptr);
    auto* nullDevice = vibe::audio::asNullRealtimeDevice (device.get());
    REQUIRE (nullDevice != nullptr);

    for (int round = 0; round < 3; ++round)
    {
        CAPTURE (round);
        CountingCallback callback;

        REQUIRE (device->open ({}, stereo(), 48000.0, 256).isEmpty());
        REQUIRE (device->isOpen());
        device->start (&callback);
        CHECK (device->isPlaying());
        CHECK (callback.aboutToStartCalls.load() == 1);

        std::this_thread::sleep_for (std::chrono::milliseconds (300));
        CHECK (callback.callbacks.load() > 10); // it runs (again)

        const auto beforeClose = Clock::now();
        device->close();
        const auto closeSeconds = secondsBetween (beforeClose, Clock::now());
        CAPTURE (closeSeconds);
        CHECK (closeSeconds < 0.5);
        CHECK_FALSE (device->isOpen());
        CHECK_FALSE (device->isPlaying());
        CHECK (callback.stoppedCalls.load() == 1);

        // The thread is gone: no callback after close().
        const auto afterClose = callback.callbacks.load();
        std::this_thread::sleep_for (std::chrono::milliseconds (50));
        CHECK (callback.callbacks.load() == afterClose);
    }

    // The same holds through Tracktion's AudioDeviceManager (close + restart of the engine's device).
    vibe::test::TempDir settings;
    vibe::EngineHostOptions options;
    options.applicationName = "VibeDAWTests";
    options.settingsDirectory = settings.path();
    options.audioDevice = vibe::AudioDeviceMode::nullRealtime;
    {
        vibe::EngineHost host (options);
        REQUIRE (host.audioDeviceError().empty());
        auto& audioDeviceManager = host.engine().getDeviceManager().deviceManager;

        vibe::test::pumpMessageLoop (100);
        const auto firstCount = host.nullAudioDevice()->getCallbackCount();
        CHECK (firstCount > 0);

        const auto beforeClose = Clock::now();
        audioDeviceManager.closeAudioDevice();
        CHECK (secondsBetween (beforeClose, Clock::now()) < 0.5);
        CHECK (host.nullAudioDevice() == nullptr);

        audioDeviceManager.restartLastAudioDevice();
        REQUIRE (host.nullAudioDevice() != nullptr);
        vibe::test::pumpMessageLoop (200);
        CHECK (host.nullAudioDevice()->getCallbackCount() > 10);
    }
}

TEST_CASE ("T-090 AC1 TransportControl playback on the null device advances 3.0 s +-3% in 3 s wall-clock",
           "[audio][realtime][transport]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    vibe::test::TempDir settings;
    vibe::EngineHostOptions options;
    options.applicationName = "VibeDAWTests";
    options.settingsDirectory = settings.path();
    options.audioDevice = vibe::AudioDeviceMode::nullRealtime;

    vibe::EngineHost host (options);
    REQUIRE (host.audioDeviceError().empty());
    REQUIRE (host.audioDeviceMode() == vibe::AudioDeviceMode::nullRealtime);
    auto* device = host.nullAudioDevice();
    REQUIRE (device != nullptr);
    CHECK (sameRate (device->getCurrentSampleRate(), 48000.0));
    CHECK (device->getCurrentBufferSizeSamples() == 256);
    CHECK (sameRate (host.engine().getDeviceManager().getSampleRate(), 48000.0));

    {
        DeviceListUpdates deviceListUpdates (host.engine().getDeviceManager());
        auto edit = tracktion::Edit::createSingleTrackEdit (host.engine());
        auto& transport = edit->getTransport();

        // Tracktion finishes some set-up asynchronously on the message thread: DeviceManager::prepareToStart
        // after the device starts, and a MIDI device rescan after a track is created (its virtual MIDI input
        // is enabled), which may chain into a second rescan. Each rescan that changes the device lists
        // rebuilds the playback contexts and stops a transport started before it (ADR-027). How long this
        // takes depends on the platform (CoreMIDI scans are slow), so wait until the device lists have
        // settled instead of for a fixed time. Should a device-list update still land in the warm-up or the
        // measurement window, that attempt does not measure the null device and is repeated (bounded).
        constexpr int maxAttempts = 3;
        bool measured = false;

        for (int attempt = 1; attempt <= maxAttempts && !measured; ++attempt)
        {
            CAPTURE (attempt);
            REQUIRE (deviceListUpdates.waitUntilSettled (50, 20.0));
            const auto updatesBefore = deviceListUpdates.get();

            transport.ensureContextAllocated();
            transport.play (false);

            const auto warmUpStart = Clock::now();
            pumpUntil (warmUpStart, 0.3); // warm-up, not measured
            auto* context = transport.getCurrentPlaybackContext();

            if (deviceListUpdates.get() != updatesBefore)
            {
                std::cout << "T-090 attempt " << attempt << ": device lists changed during warm-up, retrying"
                          << std::endl;
                transport.stop (false, true);
                continue;
            }

            REQUIRE (transport.isPlaying());
            REQUIRE (context != nullptr);

            const auto t0 = Clock::now();
            const auto p0 = context->getPosition().inSeconds();
            pumpUntil (t0, 3.0);
            const auto p1 = context->getPosition().inSeconds();
            const auto t1 = Clock::now();
            const auto stillPlaying = transport.isPlaying();
            transport.stop (false, true);

            if (deviceListUpdates.get() != updatesBefore)
            {
                std::cout << "T-090 attempt " << attempt << ": device lists changed during measurement, retrying"
                          << std::endl;
                continue;
            }

            measured = true;
            CHECK (stillPlaying);

            const auto elapsed = secondsBetween (t0, t1);
            const auto advanced = p1 - p0;
            std::ostringstream measurement;
            measurement << "wall " << elapsed << " s, position advanced " << advanced << " s, overruns "
                        << device->getOverrunCount() << ", resyncs " << device->getResyncCount() << ", realtime "
                        << device->hasRealtimePriority();
            INFO (measurement.str());
            std::cout << "T-090 measurement: " << measurement.str() << std::endl;
            CHECK (std::abs (elapsed - 3.0) < 0.03 * 3.0);
            CHECK (std::abs (advanced - 3.0) <= 0.03 * 3.0);
            CHECK (std::abs (advanced - elapsed) <= 0.03 * elapsed);
        }

        REQUIRE (measured);
    }
}

TEST_CASE ("T-090 EngineHost defaults to no audio device; the null device honours the configured setup",
           "[audio][realtime]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    vibe::test::TempDir settings;
    vibe::EngineHostOptions options;
    options.applicationName = "VibeDAWTests";
    options.settingsDirectory = settings.path();

    {
        vibe::EngineHost host (options);
        CHECK (host.audioDeviceMode() == vibe::AudioDeviceMode::none);
        CHECK (host.nullAudioDevice() == nullptr);
        CHECK (host.engine().getDeviceManager().deviceManager.getCurrentAudioDevice() == nullptr);
    }

    options.audioDevice = vibe::AudioDeviceMode::nullRealtime;
    options.sampleRate = 44100.0;
    options.bufferSize = 512;
    {
        vibe::EngineHost host (options);
        REQUIRE (host.audioDeviceError().empty());
        auto* device = host.nullAudioDevice();
        REQUIRE (device != nullptr);
        CHECK (sameRate (device->getCurrentSampleRate(), 44100.0));
        CHECK (device->getCurrentBufferSizeSamples() == 512);
        CHECK (device->getActiveInputChannels().isZero());
        CHECK (device->getActiveOutputChannels().countNumberOfSetBits() == 2);
    }

    options.bufferSize = 300; // not offered by the device
    {
        vibe::EngineHost host (options);
        CHECK_FALSE (host.audioDeviceError().empty());
    }
}
