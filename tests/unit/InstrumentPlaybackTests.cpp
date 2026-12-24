// T-144: the built-in instruments in the real playback graph (null audio device, real time): nothing that sounded
// before a bypass or a mute comes back afterwards, and drums ring over a seek, a stop, a start and a loop start.

#include "support/AudioFixtures.h"
#include "support/TestEngine.h"
#include "vibe/EngineHost.h"
#include "vibe/audio/NullAudioDevice.h"
#include "vibe/commands/CommandDispatcher.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <functional>
#include <string>
#include <utility>

using nlohmann::json;
using vibe::test::pumpMessageLoop;

namespace
{
constexpr float silence = 1.0e-4f; // -80 dBFS
constexpr float audible = 3.0e-3f; // -50 dBFS
constexpr int cymbal = 49;

/** Peaks of what the engine sends to the null device. Audio thread: atomics only. */
class PeakTap final : public vibe::audio::OutputTap
{
public:
    void outputBlock (std::int64_t, const float* const* channels, int numChannels, int numSamples) noexcept override
    {
        float peak = 0.0f;
        for (int channel = 0; channel < numChannels; ++channel)
            for (int i = 0; i < numSamples; ++i)
                peak = std::max (peak, std::abs (channels[channel][i]));
        latest.store (peak);
        auto old = highest.load();
        while (old < peak && !highest.compare_exchange_weak (old, peak))
        {
        }
        samples.fetch_add (numSamples);
    }

    std::atomic<float> latest{0.0f};
    std::atomic<float> highest{0.0f};
    std::atomic<std::int64_t> samples{0};
};

struct Fixture
{
    explicit Fixture (const std::string& pluginId)
    {
        auto* device = testEngine.engineHost().nullAudioDevice();
        REQUIRE (device != nullptr);
        device->setOutputTap (&tap);
        call ("project.new");
        track = call ("track.create", {{"kind", "midi"}}).at ("track").at ("id");
        instrument =
            call ("device.addInstrument", {{"trackId", track}, {"pluginId", pluginId}}).at ("device").at ("id");
        if (pluginId == "sampler")
        {
            const auto file = testEngine.tempDir().file ("sine.wav");
            REQUIRE (vibe::test::writeWav (file, vibe::test::sineBuffer (20.0, 262.0, 48000.0, 1), 48000.0, 16));
            call ("sampler.setSounds",
                  {{"deviceId", instrument},
                   {"sounds", json::array ({{{"filePath", file.getFullPathName().toStdString()}}})}});
        }
        else if (pluginId == "drumSynth")
        {
            call ("device.setParameter", {{"deviceId", instrument}, {"parameterId", "cymbalDecay"}, {"value", 6000}});
        }
        pumpMessageLoop (100); // the MIDI device-list update after start-up
    }

    ~Fixture()
    {
        if (auto* device = testEngine.engineHost().nullAudioDevice())
            device->setOutputTap (nullptr);
    }

    Fixture (const Fixture&) = delete;
    Fixture& operator= (const Fixture&) = delete;

    json call (const std::string& method, const json& params = json::object())
    {
        const auto result = dispatcher.dispatch (method, params);
        INFO (method << " " << params.dump() << " -> " << result.toJson().dump());
        REQUIRE (result.ok());
        return result.value();
    }

    double position() { return call ("transport.get").at ("position").get<double>(); }
    void strike() { call ("track.playNote", {{"trackId", track}, {"pitch", cymbal}, {"seconds", 0.1}}); }

    void waitFor (const std::function<bool()>& condition)
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds (10);
        while (!condition())
        {
            INFO ("position " << position() << ", last peak " << tap.latest.load());
            REQUIRE (std::chrono::steady_clock::now() < deadline);
            pumpMessageLoop (5);
        }
    }

    void waitUntilAudible()
    {
        waitFor ([this] { return tap.latest.load() > audible; });
    }

    /** Lets the device play this long (its own time, so a busy machine does not matter) and returns the peak. */
    float peakOver (double seconds)
    {
        const auto end = tap.samples.load() + std::int64_t (seconds * 48000.0);
        tap.highest.store (0.0f);
        waitFor ([&] { return tap.samples.load() >= end; });
        return tap.highest.load();
    }

    vibe::test::TestEngine testEngine{vibe::AudioDeviceMode::nullRealtime};
    vibe::commands::CommandDispatcher dispatcher{testEngine.engine()};
    PeakTap tap;
    std::string track;
    std::string instrument;
};

/** A 1 s note is silenced while it sounds; its note-off passes; then the instrument runs again. */
void checkNothingComesBack (const std::string& pluginId)
{
    Fixture f (pluginId);
    const auto clip = f.call ("clip.createMidi", {{"trackId", f.track}, {"start", 0}, {"length", 4}});
    f.call ("notes.add",
            {{"clipId", clip.at ("clip").at ("id")},
             {"notes", json::array ({{{"pitch", cymbal}, {"start", 0}, {"length", 2}, {"velocity", 127}}})}});
    pumpMessageLoop (50);

    const auto check = [&f] (const std::string& what, const std::function<void (bool)>& silenceInstrument)
    {
        INFO (what);
        f.call ("transport.setPosition", {{"position", 0}});
        f.call ("transport.play");
        f.waitUntilAudible();
        silenceInstrument (true);
        f.waitFor ([&f] { return f.position() > 2.5; });
        CHECK (f.peakOver (0.1) < silence);
        silenceInstrument (false);
        CHECK (f.peakOver (0.4) < silence);

        // It still plays.
        f.strike();
        f.waitUntilAudible();
        f.call ("transport.stop");
    };
    check ("bypass", [&f] (bool on) { f.call ("device.setBypass", {{"deviceId", f.instrument}, {"bypassed", on}}); });
    check ("mute", [&f] (bool on) { f.call ("track.setMute", {{"trackId", f.track}, {"muted", on}}); });
}
} // namespace

TEST_CASE ("T-144 a note of the synth does not hang after a bypass or a mute", "[synth][realtime]")
{
    checkNothingComesBack ("synth");
}

TEST_CASE ("T-144 a note of the sampler does not hang after a bypass or a mute", "[sampler][realtime]")
{
    checkNothingComesBack ("sampler");
}

TEST_CASE ("T-144 a drum does not ring on after a bypass or a mute", "[drumsynth][realtime]")
{
    checkNothingComesBack ("drumSynth");
}

TEST_CASE ("T-144 drums ring over a seek, a stop, a start and a loop start, and end at a mute", "[drumsynth][realtime]")
{
    Fixture f ("drumSynth");
    const auto checkRinging = [&f] (const char* after)
    {
        INFO (after);
        (void)f.peakOver (0.05);
        CHECK (f.peakOver (0.05) > audible);
    };
    f.call ("transport.play");
    f.strike();
    f.waitUntilAudible();

    f.call ("transport.setPosition", {{"position", 64}});
    f.waitFor ([&f] { return f.position() > 64.0; });
    checkRinging ("seek");

    f.call ("transport.stop");
    checkRinging ("stop");

    f.call ("transport.setLoop", {{"enabled", true}, {"start", 0}, {"length", 1}}); // 0.5 s
    f.call ("transport.play");
    checkRinging ("start");
    auto last = f.position();
    f.waitFor (
        [&]
        {
            const auto now = f.position();
            return now < std::exchange (last, now);
        });
    checkRinging ("loop start");
    CHECK (f.position() < 1.1);

    f.call ("track.setMute", {{"trackId", f.track}, {"muted", true}});
    (void)f.peakOver (0.1);
    CHECK (f.peakOver (0.05) < silence);
    f.call ("track.setMute", {{"trackId", f.track}, {"muted", false}});
    CHECK (f.peakOver (0.4) < silence);
}
