// T-125: live notes on a track's instrument (track.noteOn, track.noteOff, track.playNote).
// AC1: a live note on a stopped transport sounds at the output (null device tap) and stops at note off.
// AC2: a note left on by a disconnected client stops: RpcServerTests.cpp ("T-125 AC2 ...", a real connection); here the
//      ownership rules (two clients on one key).
// AC3: a preview during recording is not in the take: RecordingTests.cpp ("T-125 AC3 ..."); here the project stays
// clean. Also: transport playing, fast repeats, chords, time limit, bypass, mute, and deleting the track, its
// instrument or the project while a note sounds; removing the last track input; an offline render; the
// message-to-audio-thread hand-over (audio::LiveNoteInput) and the graph node on their own; tracks in groups (T-122,
// T-123).

#include "support/AllocationCounter.h"
#include "support/TestEngine.h"
#include "vibe/EngineHost.h"
#include "vibe/audio/LiveNoteInput.h"
#include "vibe/audio/NullAudioDevice.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/LiveNotes.h"
#include "vibe/model/Project.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

using nlohmann::json;
using vibe::audio::LiveNoteInput;
using vibe::commands::CommandDispatcher;
using vibe::commands::ErrorCode;
using vibe::test::pumpMessageLoop;

namespace
{
using Clock = std::chrono::steady_clock;

constexpr float silence = 1.0e-4f; // -80 dBFS
constexpr float loud = 0.02f;

/** The peak of everything the engine sent to the null device since the last take(). Audio thread: atomics only. */
class PeakTap final : public vibe::audio::OutputTap
{
public:
    void outputBlock (std::int64_t, const float* const* channels, int numChannels, int numSamples) noexcept override
    {
        float blockPeak = 0.0f;
        for (int channel = 0; channel < numChannels; ++channel)
            for (int i = 0; i < numSamples; ++i)
                blockPeak = std::max (blockPeak, std::abs (channels[channel][i]));
        auto old = peak.load();
        while (old < blockPeak && !peak.compare_exchange_weak (old, blockPeak))
        {
        }
        latest.store (blockPeak);
    }

    [[nodiscard]] float take() noexcept { return peak.exchange (0.0f); }
    [[nodiscard]] float now() const noexcept { return latest.load(); }

private:
    std::atomic<float> peak{0.0f};
    std::atomic<float> latest{0.0f};
};

struct Fixture
{
    Fixture()
        : dispatcher (testEngine.engine())
    {
        auto* device = testEngine.engineHost().nullAudioDevice();
        REQUIRE (device != nullptr);
        device->setOutputTap (&tap);
        call ("project.new");
        track = synthTrack();
        pumpMessageLoop (100); // the MIDI device-list update after start-up
    }

    ~Fixture()
    {
        if (auto* device = testEngine.engineHost().nullAudioDevice())
            device->setOutputTap (nullptr);
    }

    Fixture (const Fixture&) = delete;
    Fixture& operator= (const Fixture&) = delete;

    json call (const std::string& method, const json& params = json::object(), std::uint64_t client = 0)
    {
        dispatcher.context().setCaller (client);
        const auto result = dispatcher.dispatch (method, params);
        dispatcher.context().setCaller (0);
        INFO (method << " " << params.dump() << " -> " << result.toJson().dump());
        REQUIRE (result.ok());
        return result.value();
    }

    json errorOf (const std::string& method, const json& params, ErrorCode expected)
    {
        const auto result = dispatcher.dispatch (method, params);
        INFO (method << " " << params.dump() << " -> " << result.toJson().dump());
        REQUIRE_FALSE (result.ok());
        CHECK (result.error().code == expected);
        return result.error().data;
    }

    std::string synthTrack()
    {
        const auto id = call ("track.create", {{"kind", "midi"}}).at ("track").at ("id").get<std::string>();
        instrument = call ("device.addInstrument", {{"trackId", id}}).at ("device").at ("id").get<std::string>();
        return id;
    }

    std::string group (const std::vector<std::string>& trackIds)
    {
        return call ("track.group", {{"trackIds", trackIds}}).at ("group").at ("id").get<std::string>();
    }

    void noteOn (int pitch, std::uint64_t client = 0)
    {
        CHECK (call ("track.noteOn", {{"trackId", track}, {"pitch", pitch}}, client).at ("maxSeconds") == 30.0);
    }

    bool noteOff (int pitch, std::uint64_t client = 0)
    {
        return call ("track.noteOff", {{"trackId", track}, {"pitch", pitch}}, client).at ("stopped").get<bool>();
    }

    bool waitFor (const std::function<bool()>& condition, double seconds = 5.0)
    {
        const auto deadline = Clock::now() + std::chrono::duration<double> (seconds);
        while (!condition())
        {
            if (Clock::now() > deadline)
                return false;
            pumpMessageLoop (5);
        }
        return true;
    }

    /** Waits until the output is loud, and then checks that it stays so for 200 ms. */
    void requireSounding()
    {
        REQUIRE (waitFor ([&] { return tap.now() > loud; }));
        for (int i = 0; i < 10; ++i)
        {
            pumpMessageLoop (20);
            REQUIRE (tap.now() > loud);
        }
    }

    /** The output is silent for 200 ms on end, at the latest within 3 s (release tails; a hanging note never ends). */
    void requireSilent()
    {
        const auto deadline = Clock::now() + std::chrono::seconds (3);
        float peak = 1.0f;
        while (peak >= silence && Clock::now() < deadline)
        {
            (void)tap.take();
            pumpMessageLoop (200);
            peak = tap.take();
        }
        REQUIRE (peak < silence);
    }

    vibe::model::LiveNotes& notes() { return dispatcher.context().project()->liveNotes(); }

    vibe::test::TestEngine testEngine{vibe::AudioDeviceMode::nullRealtime};
    CommandDispatcher dispatcher;
    PeakTap tap;
    std::string track;
    std::string instrument;
};

/** A graph node that sends a number of clip-like MIDI messages in every block, and two channels of silence. */
class MidiSourceNode final : public tracktion::graph::Node
{
public:
    static constexpr int mostMessages = 256;
    int messagesPerBlock = 0;

    tracktion::graph::NodeProperties getNodeProperties() override
    {
        tracktion::graph::NodeProperties props;
        props.hasAudio = true;
        props.hasMidi = true;
        props.numberOfChannels = 2;
        return props;
    }

    bool isReadyToProcess() override { return true; }

    void process (ProcessContext& pc) override
    {
        for (int i = 0; i < messagesPerBlock; ++i)
            pc.buffers.midi.addMidiMessage (juce::MidiMessage::controllerEvent (1, 1, i % 128), 0.001, {});
    }
};

/** One processed block as "+60" / "-60" per message. */
std::vector<int> blockOf (LiveNoteInput& input, bool active = true)
{
    tracktion::MidiMessageArray midi;
    input.process (midi, active);
    std::vector<int> messages;
    for (const auto& message : midi)
        messages.push_back (message.isNoteOn() ? message.getNoteNumber() : -message.getNoteNumber());
    return messages;
}
} // namespace

TEST_CASE ("T-125 AC1 a live note on a stopped transport sounds at the output and stops at note off",
           "[livenotes][realtime]")
{
    Fixture f;
    f.requireSilent();
    const auto before = f.call ("transport.get");
    REQUIRE (before.at ("playing") == false);

    // The track has no input, is not armed and has no clips.
    f.noteOn (60);
    f.requireSounding();
    CHECK (f.call ("transport.get").at ("playing") == false);
    CHECK (f.call ("transport.get").at ("position") == before.at ("position"));

    CHECK (f.noteOff (60));
    f.requireSilent();
    CHECK_FALSE (f.noteOff (60)); // already released: not an error
}

TEST_CASE ("T-125 AC1 a live note goes through the track's effects and fader", "[livenotes][realtime]")
{
    Fixture f;
    f.noteOn (60);
    f.requireSounding();
    f.call ("track.setMute", {{"trackId", f.track}, {"muted", true}});
    f.requireSilent();
    // Released while muted: nothing hangs after the track is unmuted.
    CHECK (f.noteOff (60));
    pumpMessageLoop (50);
    f.call ("track.setMute", {{"trackId", f.track}, {"muted", false}});
    f.requireSilent();

    // A delay keeps repeating the note after its note off (and the synth's 150 ms release).
    f.call ("device.addEffect", {{"trackId", f.track}, {"pluginId", "delay"}});
    f.noteOn (60);
    f.requireSounding();
    CHECK (f.noteOff (60));
    pumpMessageLoop (250);
    (void)f.tap.take();
    pumpMessageLoop (500);
    CHECK (f.tap.take() > silence);
}

TEST_CASE ("T-125 AC1 a live note sounds while the transport plays and does not stop it", "[livenotes][realtime]")
{
    Fixture f;
    f.call ("transport.play");
    REQUIRE (f.waitFor ([&] { return f.call ("transport.get").at ("position").get<double>() > 0.2; }));
    f.requireSilent();
    f.noteOn (64);
    f.requireSounding();
    CHECK (f.call ("transport.get").at ("playing") == true);
    CHECK (f.noteOff (64));
    f.requireSilent();
    CHECK (f.dispatcher.context().project()->playback().restartCount() == 0);

    // As the schema says: stopping and starting the transport end the note, looping does not.
    f.noteOn (64);
    f.requireSounding();
    f.call ("transport.stop");
    f.requireSilent();
    CHECK (f.noteOff (64));

    f.noteOn (64);
    f.requireSounding();
    f.call ("transport.play");
    f.requireSilent();
    CHECK (f.noteOff (64));

    f.noteOn (64);
    f.requireSounding();
    f.call ("transport.pause"); // T-189
    f.requireSilent();
    CHECK (f.noteOff (64));

    f.call ("transport.stop");
    f.call ("transport.setPosition", {{"position", 0.0}});
    f.call ("transport.setLoop", {{"start", 0.0}, {"length", 2.0}, {"enabled", true}});
    f.call ("transport.play");
    pumpMessageLoop (100);
    f.noteOn (64);
    REQUIRE (f.waitFor ([&] { return f.tap.now() > loud; }));
    for (int i = 0; i < 8; ++i)
        f.requireSounding(); // 1.6 s: at least one jump back to the start of the 1 s loop
    CHECK (f.noteOff (64));
    f.requireSilent();
}

TEST_CASE ("T-125 AC1 track.playNote ends by itself after its length", "[livenotes][realtime]")
{
    Fixture f;
    f.noteOn (60); // allocates the playback context, so that the measured time below is only the note's
    CHECK (f.noteOff (60));
    f.requireSilent();

    CHECK (f.call ("track.playNote", {{"trackId", f.track}, {"pitch", 60}}).at ("seconds") == 0.5);
    CHECK (f.notes().count() == 1);
    REQUIRE (f.waitFor ([&] { return f.notes().count() == 0; }, 2.0));

    const auto start = Clock::now();
    CHECK (f.call ("track.playNote", {{"trackId", f.track}, {"pitch", 60}, {"velocity", 127}, {"seconds", 0.3}})
               .at ("seconds") == 0.3);
    REQUIRE (f.waitFor ([&] { return f.tap.now() > loud; }));
    REQUIRE (f.waitFor ([&] { return f.notes().count() == 0; }, 2.0));
    CHECK (Clock::now() - start >= std::chrono::milliseconds (299));
    f.requireSilent();

    // Ended early by track.noteOff.
    f.call ("track.playNote", {{"trackId", f.track}, {"pitch", 60}, {"seconds", 30}});
    f.requireSounding();
    CHECK (f.noteOff (60));
    f.requireSilent();
}

TEST_CASE ("T-125 AC3 live notes leave the project clean: no undo step, no unsaved change", "[livenotes][realtime]")
{
    Fixture f;
    const auto folder = f.testEngine.tempDir().file ("Clean.vibe").getFullPathName().toStdString();
    f.call ("project.save", {{"path", folder}});
    const auto project = f.call ("project.get");
    const auto history = f.call ("edit.getHistory");
    REQUIRE (project.at ("dirty") == false);

    f.noteOn (60);
    f.call ("track.playNote", {{"trackId", f.track}, {"pitch", 67}, {"seconds", 0.05}});
    pumpMessageLoop (200);
    CHECK (f.call ("project.get") == project);
    CHECK (f.noteOff (60));
    pumpMessageLoop (200);
    CHECK (f.call ("project.get") == project);
    CHECK (f.call ("edit.getHistory") == history);
}

TEST_CASE ("T-125 AC2 two clients can hold the same key; each ends only its own note", "[livenotes][realtime]")
{
    Fixture f;
    f.noteOn (60, 1);
    f.noteOn (60, 2);
    f.requireSounding();
    CHECK_FALSE (f.noteOff (60, 3));
    CHECK (f.noteOff (60, 1));
    f.requireSounding(); // client 2 still holds it
    f.noteOn (62, 1);
    f.dispatcher.releaseLiveNotesOf (2);
    f.requireSounding(); // client 1's other note
    f.dispatcher.releaseLiveNotesOf (1);
    CHECK (f.notes().count() == 0);
    f.requireSilent();
}

TEST_CASE ("T-125 every live note has a time limit", "[livenotes][realtime]")
{
    Fixture f;
    f.noteOn (60);
    f.requireSounding();
    f.notes().releaseExpired (Clock::now() + std::chrono::seconds (25));
    CHECK (f.notes().count() == 1);
    f.notes().releaseExpired (Clock::now() + std::chrono::seconds (31));
    CHECK (f.notes().count() == 0);
    f.requireSilent();
    CHECK_FALSE (f.noteOff (60));

    // An older preview of the same key does not cut a newer one, nor a held key.
    f.call ("track.playNote", {{"trackId", f.track}, {"pitch", 60}, {"seconds", 0.1}});
    f.noteOn (60);
    pumpMessageLoop (300);
    CHECK (f.notes().count() == 1);
    f.requireSounding();
    CHECK (f.noteOff (60));
    f.requireSilent();
}

TEST_CASE ("T-125 chords and fast repeated notes sound and leave nothing hanging", "[livenotes][realtime]")
{
    Fixture f;
    for (const int pitch : {60, 64, 67, 72})
        f.noteOn (pitch);
    f.requireSounding();
    CHECK (f.notes().count() == 4);
    for (const int pitch : {60, 64, 67})
        CHECK (f.noteOff (pitch));
    f.requireSounding(); // the last note of the chord
    CHECK (f.noteOff (72));
    f.requireSilent();

    // A tap shorter than an audio block still sounds.
    f.noteOn (60);
    CHECK (f.noteOff (60));
    CHECK (f.waitFor ([&] { return f.tap.take() > silence; }));
    f.requireSilent();

    for (int i = 0; i < 300; ++i)
    {
        f.noteOn (60 + i % 3);
        if (i % 7 == 0)
            pumpMessageLoop (2);
        CHECK (f.noteOff (60 + i % 3));
    }
    CHECK (f.notes().count() == 0);
    f.requireSilent();
}

TEST_CASE ("T-125 deleting the track, its instrument or the project while a note sounds is safe",
           "[livenotes][realtime]")
{
    Fixture f;

    SECTION ("the instrument, and undo")
    {
        f.noteOn (60);
        f.requireSounding();
        f.call ("device.remove", {{"deviceId", f.instrument}});
        f.requireSilent();
        const auto data = f.errorOf ("track.noteOn", {{"trackId", f.track}, {"pitch", 60}}, ErrorCode::invalidParams);
        CHECK (data.at ("path") == "params.trackId");
        CHECK (f.noteOff (60));
        f.call ("edit.undo");
        f.requireSilent();
        f.noteOn (60);
        f.requireSounding();
        CHECK (f.noteOff (60));
        f.requireSilent();
    }

    SECTION ("the instrument, replaced at once")
    {
        f.noteOn (60);
        f.requireSounding();
        f.call ("device.addInstrument", {{"trackId", f.track}});
        f.requireSilent(); // the old key press is not repeated on the new instrument
        CHECK (f.noteOff (60));
        // A note right after the instrument was added, before Tracktion has rebuilt the graph, is not lost.
        f.call ("device.addInstrument", {{"trackId", f.track}});
        f.noteOn (62);
        f.requireSounding();
        CHECK (f.noteOff (62));
        f.requireSilent();
    }

    SECTION ("the track, and undo")
    {
        f.noteOn (60);
        f.requireSounding();
        f.call ("track.delete", {{"trackId", f.track}});
        f.requireSilent();
        const auto data = f.errorOf ("track.noteOn", {{"trackId", f.track}, {"pitch", 60}}, ErrorCode::trackNotFound);
        CHECK (data.at ("trackId") == f.track);
        CHECK (f.noteOff (60)); // the client's key up arrives after the deletion
        CHECK_FALSE (f.noteOff (60));
        f.call ("edit.undo");
        f.requireSilent();
    }

    SECTION ("the project")
    {
        f.noteOn (60);
        f.requireSounding();
        f.call ("project.new");
        f.requireSilent();
        CHECK (f.notes().count() == 0);
        CHECK_FALSE (f.noteOff (60));
    }
}

TEST_CASE ("T-125 a live note on a track in a group goes through the group's effects, fader, mute and solo",
           "[livenotes][groups][realtime]")
{
    Fixture f;
    const auto other = f.call ("track.create", {{"kind", "midi"}}).at ("track").at ("id").get<std::string>();
    const auto inner = f.group ({f.track});
    const auto outer = f.group ({inner});
    const auto mute = [&] (const std::string& id, bool muted)
    { f.call ("track.setMute", {{"trackId", id}, {"muted", muted}}); };
    const auto solo = [&] (const std::string& id, bool soloed)
    { f.call ("track.setSolo", {{"trackId", id}, {"soloed", soloed}}); };

    const auto strike = [&]
    {
        f.noteOn (60);
        f.requireSounding();
    };
    // Silencing a track ends the notes on it (Tracktion sends "all notes off"), with and without a group. The key is
    // released while silenced: nothing hangs once the track can be heard again.
    const auto releaseSilenced = [&]
    {
        f.requireSilent();
        CHECK (f.noteOff (60));
        pumpMessageLoop (50);
    };

    for (const auto& id : {f.track, inner, outer})
    {
        INFO ("track or group " << id);
        strike();
        mute (id, true);
        f.requireSilent();
        mute (id, false);
        f.requireSilent();
        CHECK (f.noteOff (60));

        // Struck right after the mute, mostly before the audio thread has seen it: accepted, but never heard.
        for (int i = 0; i < 5; ++i)
        {
            mute (id, true);
            f.noteOn (60);
            releaseSilenced();
            mute (id, false);
            f.requireSilent();
        }

        strike();
        f.call ("mixer.setVolume", {{"trackId", id}, {"volumeDb", -100}});
        f.requireSilent();
        f.call ("mixer.setVolume", {{"trackId", id}, {"volumeDb", 0}});
        f.requireSounding(); // a fader does not end the note
        CHECK (f.noteOff (60));
        f.requireSilent();
    }

    strike();
    solo (other, true);
    releaseSilenced();
    for (const auto& id : {outer, inner, f.track})
    {
        INFO ("soloed track or group " << id);
        solo (id, true);
        strike();
        solo (id, false);
        releaseSilenced();
    }
    solo (f.track, true);
    strike();
    mute (outer, true); // a muted group wins over a soloed track in it
    releaseSilenced();
    mute (outer, false);
    solo (f.track, false);
    solo (other, false);
    f.requireSilent();

    // The delay on the group keeps repeating the note after its note off (and the synth's 150 ms release).
    f.call ("device.addEffect", {{"trackId", outer}, {"pluginId", "delay"}});
    f.noteOn (60);
    f.requireSounding();
    CHECK (f.noteOff (60));
    pumpMessageLoop (250);
    (void)f.tap.take();
    pumpMessageLoop (500);
    CHECK (f.tap.take() > silence);
}

TEST_CASE ("T-125 grouping, moving, ungrouping and deleting while a live note is held leave nothing hanging",
           "[livenotes][groups][realtime]")
{
    Fixture f;
    // The held note may end with the change, but releasing it must work and leave silence; then the track plays again.
    const auto releaseAndPlayAgain = [&]
    {
        pumpMessageLoop (100);
        CHECK (f.noteOff (60));
        f.requireSilent();
        f.noteOn (62);
        f.requireSounding();
        CHECK (f.noteOff (62));
        f.requireSilent();
    };
    const auto hold = [&]
    {
        f.noteOn (60);
        f.requireSounding();
    };

    SECTION ("group, ungroup, and undo and redo of both")
    {
        hold();
        const auto group = f.group ({f.track});
        releaseAndPlayAgain();
        hold();
        f.call ("track.ungroup", {{"trackId", group}});
        releaseAndPlayAgain();
        for (const std::string step : {"edit.undo", "edit.undo", "edit.redo", "edit.redo"})
        {
            INFO (step);
            hold();
            f.call (step);
            releaseAndPlayAgain();
        }
    }

    SECTION ("a group with an effect is dissolved")
    {
        const auto group = f.group ({f.track});
        f.call ("device.addEffect", {{"trackId", group}, {"pluginId", "delay"}});
        hold();
        f.call ("track.ungroup", {{"trackId", group}});
        releaseAndPlayAgain();
    }

    SECTION ("several changes at once, and a release before the graph is rebuilt")
    {
        hold();
        const auto group = f.group ({f.track});
        f.call ("track.ungroup", {{"trackId", group}});
        f.group ({f.track});
        CHECK (f.noteOff (60));
        f.requireSilent();
    }

    SECTION ("the group of the track is deleted, and undo (T-123)")
    {
        const auto group = f.group ({f.track});
        hold();
        f.call ("track.delete", {{"trackId", group}});
        f.requireSilent();
        f.errorOf ("track.noteOn", {{"trackId", f.track}, {"pitch", 60}}, ErrorCode::trackNotFound);
        CHECK (f.noteOff (60)); // the client's key up arrives after the deletion
        CHECK_FALSE (f.noteOff (60));
        f.call ("edit.undo");
        f.requireSilent();
        hold();
        releaseAndPlayAgain();
    }

    SECTION ("the track is moved into a group and out of it, and its group into another one (T-123)")
    {
        const auto other = f.call ("track.create", {{"kind", "audio"}}).at ("track").at ("id").get<std::string>();
        const auto inner = f.group ({other});
        const auto another = f.call ("track.create", {{"kind", "audio"}}).at ("track").at ("id").get<std::string>();
        const auto outer = f.group ({another});
        // Order: track, inner (other), outer (another).
        hold();
        f.call ("track.move", {{"trackId", f.track}, {"index", 1}, {"parentId", inner}});
        releaseAndPlayAgain();
        hold();
        f.call ("track.move", {{"trackId", inner}, {"index", 1}, {"parentId", outer}});
        releaseAndPlayAgain();
        hold();
        f.call ("track.move", {{"trackId", f.track}, {"index", 0}, {"parentId", nullptr}});
        releaseAndPlayAgain();
        for (const std::string step : {"edit.undo", "edit.undo", "edit.undo", "edit.redo"})
        {
            INFO (step);
            hold();
            f.call (step);
            releaseAndPlayAgain();
        }
    }

    SECTION ("the track in the group is deleted, and undo")
    {
        f.group ({f.track});
        hold();
        f.call ("track.delete", {{"trackId", f.track}});
        f.requireSilent();
        CHECK (f.noteOff (60));
        CHECK_FALSE (f.noteOff (60));
        f.call ("edit.undo");
        f.requireSilent();
        hold();
        releaseAndPlayAgain();
    }
}

TEST_CASE ("T-125 a held note does not come back after unmute if the graph is rebuilt right after the mute",
           "[livenotes][groups][realtime]")
{
    Fixture f;
    const auto mute = [&] (bool muted) { f.call ("track.setMute", {{"trackId", f.track}, {"muted", muted}}); };
    // Mostly no block sees the mute before the new graph starts, so the instrument gets no "all notes off".
    for (int i = 0; i < 6; ++i)
    {
        INFO ("round " << i);
        const bool releasedWhileMuted = i % 2 == 1;
        f.noteOn (60);
        f.requireSounding();
        mute (true);
        const auto group = f.group ({f.track});
        f.requireSilent();
        if (releasedWhileMuted)
            CHECK (f.noteOff (60));
        pumpMessageLoop (50);
        mute (false);
        f.requireSilent();
        if (!releasedWhileMuted)
            CHECK (f.noteOff (60));
        f.requireSilent();
        f.noteOn (60); // the key works again
        f.requireSounding();
        CHECK (f.noteOff (60));
        f.requireSilent();
        f.call ("track.ungroup", {{"trackId", group}});
    }
}

TEST_CASE ("T-125 live note commands refuse a group; track.noteOff has nothing to stop there", "[livenotes][groups]")
{
    vibe::test::TestEngine testEngine; // no audio device: the group is refused before that matters
    CommandDispatcher dispatcher (testEngine.engine());
    const auto call = [&] (const std::string& method, const json& params)
    {
        const auto result = dispatcher.dispatch (method, params);
        INFO (method << " " << params.dump() << " -> " << result.toJson().dump());
        REQUIRE (result.ok());
        return result.value();
    };
    call ("project.new", json::object());
    const auto track = call ("track.create", {{"kind", "midi"}}).at ("track").at ("id");
    call ("device.addInstrument", {{"trackId", track}});
    const auto group = call ("track.group", {{"trackIds", json::array ({track})}}).at ("group").at ("id");

    for (const std::string method : {"track.noteOn", "track.playNote"})
    {
        const auto result = dispatcher.dispatch (method, {{"trackId", group}, {"pitch", 60}});
        INFO (method << " -> " << result.toJson().dump());
        REQUIRE_FALSE (result.ok());
        CHECK (result.error().code == ErrorCode::invalidParams);
        CHECK (result.error().data.at ("path") == "params.trackId");
        CHECK (result.error().message.find ("is a group") != std::string::npos);
    }
    CHECK (call ("track.noteOff", {{"trackId", group}, {"pitch", 60}}).at ("stopped") == false);
}

TEST_CASE ("T-125 a key released while the instrument is bypassed does not hang afterwards", "[livenotes][realtime]")
{
    Fixture f;
    f.noteOn (60);
    f.requireSounding();
    f.call ("device.setBypass", {{"deviceId", f.instrument}, {"bypassed", true}});
    f.requireSilent();
    CHECK (f.noteOff (60));
    pumpMessageLoop (50);
    f.call ("device.setBypass", {{"deviceId", f.instrument}, {"bypassed", false}});
    f.requireSilent();
}

TEST_CASE ("T-125 live note commands refuse tracks without an instrument and bad values", "[livenotes]")
{
    vibe::test::TestEngine testEngine; // no audio device
    CommandDispatcher dispatcher (testEngine.engine());
    const auto errorOf = [&] (const std::string& method, const json& params)
    {
        const auto result = dispatcher.dispatch (method, params);
        INFO (method << " " << params.dump() << " -> " << result.toJson().dump());
        REQUIRE_FALSE (result.ok());
        return std::pair{result.error().code, result.error().data};
    };
    CHECK (errorOf ("track.noteOn", {{"trackId", "1"}, {"pitch", 60}}).first == ErrorCode::noProject);
    REQUIRE (dispatcher.dispatch ("project.new").ok());
    const auto created = dispatcher.dispatch ("track.create", {{"kind", "midi"}});
    REQUIRE (created.ok());
    const auto track = created.value().at ("track").at ("id").get<std::string>();

    for (const std::string method : {"track.noteOn", "track.playNote"})
    {
        CHECK (errorOf (method, {{"trackId", "nope"}, {"pitch", 60}}).first == ErrorCode::trackNotFound);
        CHECK (errorOf (method, {{"trackId", track}, {"pitch", 60}}).first == ErrorCode::invalidParams);
        CHECK (errorOf (method, {{"trackId", "master"}, {"pitch", 60}}).first == ErrorCode::invalidParams);
        CHECK (errorOf (method, {{"trackId", track}, {"pitch", 128}}).first == ErrorCode::invalidParams);
        CHECK (errorOf (method, {{"trackId", track}, {"pitch", 60}, {"velocity", 0}}).first ==
               ErrorCode::invalidParams);
    }
    CHECK (errorOf ("track.playNote", {{"trackId", track}, {"pitch", 60}, {"seconds", 31}}).first ==
           ErrorCode::invalidParams);

    REQUIRE (dispatcher.dispatch ("device.addInstrument", {{"trackId", track}}).ok());
    const auto noDevice = errorOf ("track.noteOn", {{"trackId", track}, {"pitch", 60}});
    CHECK (noDevice.first == ErrorCode::notSupported);
    CHECK (noDevice.second.at ("reason") == "no_audio_device");
}

TEST_CASE ("T-125 the key state reaches the audio thread without losing notes", "[livenotes]")
{
    LiveNoteInput input;
    CHECK (blockOf (input).empty());

    input.noteOn (60, 100);
    CHECK (input.isHeld (60));
    CHECK (blockOf (input) == std::vector{60});
    CHECK (blockOf (input).empty());
    input.noteOff (60);
    CHECK (blockOf (input) == std::vector{-60});
    CHECK (blockOf (input).empty());
    input.noteOff (60);
    CHECK (blockOf (input).empty());

    SECTION ("pressed and released within one block: the note-off follows a block later")
    {
        input.noteOn (60, 100);
        input.noteOff (60);
        CHECK (blockOf (input) == std::vector{60});
        CHECK (blockOf (input) == std::vector{-60});
        CHECK (blockOf (input).empty());
    }
    SECTION ("pressed again while it sounds: released, then struck again")
    {
        input.noteOn (60, 100);
        CHECK (blockOf (input) == std::vector{60});
        input.noteOn (60, 90);
        CHECK (blockOf (input) == std::vector{-60, 60});
        input.noteOff (60);
        input.noteOn (60, 80);
        input.noteOff (60);
        CHECK (blockOf (input) == std::vector{-60, 60});
        CHECK (blockOf (input) == std::vector{-60});
    }
    SECTION ("bypassed instrument: no note-ons, the note-off waits")
    {
        input.noteOn (60, 100);
        CHECK (blockOf (input) == std::vector{60});
        input.noteOff (60);
        input.noteOn (62, 100);
        CHECK (blockOf (input, false).empty());
        CHECK (blockOf (input, false).empty());
        CHECK (blockOf (input, true) == std::vector{-60});
        input.noteOff (62);
        CHECK (blockOf (input).empty());
    }
    SECTION ("silenced track: a note still held ends when the instrument runs again, and does not come back")
    {
        input.noteOn (60, 100);
        input.noteOn (62, 100);
        CHECK (blockOf (input) == std::vector{60, 62});
        for (int i = 0; i < 2; ++i)
        {
            input.trackSilenced();
            CHECK (blockOf (input, false).empty());
        }
        input.noteOn (62, 90); // struck in the block in which the track is heard again: sounds
        CHECK (blockOf (input) == std::vector{-60, -62, 62});
        CHECK (blockOf (input).empty());
        input.noteOff (60);
        CHECK (blockOf (input).empty());
        input.noteOff (62);
        CHECK (blockOf (input) == std::vector{-62});
    }
    SECTION ("bypassed instrument: a note still held goes on afterwards")
    {
        input.noteOn (60, 100);
        CHECK (blockOf (input) == std::vector{60});
        CHECK (blockOf (input, false).empty());
        CHECK (blockOf (input).empty());
        input.noteOff (60);
        CHECK (blockOf (input) == std::vector{-60});
    }
    SECTION ("the count of note-ons wraps")
    {
        for (int i = 0; i < (1 << 24) + 5; ++i)
            input.noteOn (127, 127);
        CHECK (blockOf (input) == std::vector{127});
    }
    SECTION ("all keys at once, without allocating")
    {
        tracktion::MidiMessageArray midi;
        midi.reserve (LiveNoteInput::maxMessagesPerBlock);
        const auto* const storage = midi.begin();
        for (int round = 0; round < 2; ++round)
            for (int pitch = 0; pitch < LiveNoteInput::numKeys; ++pitch)
            {
                input.noteOn (pitch, 1 + pitch % 127);
                if (round == 0 && pitch == LiveNoteInput::numKeys - 1)
                    input.process (midi, true);
            }
        midi.clear();
        long allocations = 0;
        {
            const vibe::test::ScopedAllocationCount count;
            input.process (midi, true);
            allocations = count.count();
        }
        CHECK (allocations == 0);
        CHECK (midi.size() == LiveNoteInput::maxMessagesPerBlock);
        CHECK (midi.begin() == storage); // juce::Array allocates with malloc, which the counter does not see
    }
}

TEST_CASE ("T-125 review the live note node does not allocate in process", "[livenotes]")
{
    vibe::test::TestEngine testEngine; // no audio device
    const auto edit = tracktion::Edit::createSingleTrackEdit (testEngine.engine());
    const tracktion::Plugin::Ptr instrument = edit->getMasterVolumePlugin(); // the node only asks if it is enabled
    REQUIRE (instrument != nullptr);
    REQUIRE (instrument->isEnabled());

    constexpr int blockSize = 64;
    const auto notes = std::make_shared<LiveNoteInput>();
    auto sourceNode = std::make_unique<MidiSourceNode>();
    auto& clips = *sourceNode;
    tracktion::graph::Node& source = clips;
    const auto node = vibe::audio::makeLiveNoteNode (std::move (sourceNode), notes, instrument, [] { return true; });
    tracktion::graph::NodeGraph graph;
    const tracktion::graph::PlaybackInitialisationInfo info{48000.0, blockSize, graph};
    source.initialise (info);
    node->initialise (info);

    std::int64_t position = 0;
    const auto allocationsInBlock = [&]
    {
        const juce::Range<std::int64_t> range (position, position + blockSize);
        position += blockSize;
        source.prepareForNextBlock (range);
        node->prepareForNextBlock (range);
        source.process (blockSize, range);
        const vibe::test::ScopedAllocationCount count;
        node->process (blockSize, range);
        return count.count();
    };
    const auto strikeAllKeys = [&]
    {
        for (int pitch = 0; pitch < LiveNoteInput::numKeys; ++pitch)
            notes->noteOn (pitch, 100);
    };

    // The first block takes the reserved buffer: it has storage although there was no message yet.
    CHECK (allocationsInBlock() == 0);
    const auto& midi = node->getProcessedOutput().midi;
    REQUIRE (midi.isEmpty());
    const auto* const storage = midi.begin();
    REQUIRE (storage != nullptr);

    clips.messagesPerBlock = MidiSourceNode::mostMessages;
    strikeAllKeys();
    CHECK (allocationsInBlock() == 0);
    CHECK (midi.size() == LiveNoteInput::numKeys + MidiSourceNode::mostMessages);
    CHECK (midi.begin() == storage);
    CHECK (midi.begin()->isNoteOn()); // the live notes go first

    // The most messages the node can add, twice: every key is released and struck again. The allocation counter does
    // not see juce::Array's malloc, so the buffer must also stay where it is.
    for (int block = 0; block < 2; ++block)
    {
        strikeAllKeys();
        CHECK (allocationsInBlock() == 0);
        CHECK (midi.size() == LiveNoteInput::maxMessagesPerBlock + MidiSourceNode::mostMessages);
        CHECK (midi.begin() == storage);
    }
    CHECK (allocationsInBlock() == 0); // no live notes due
    CHECK (midi.size() == MidiSourceNode::mostMessages);
    CHECK (midi.begin() == storage);
}

TEST_CASE ("T-125 review removing the last track input while stopped does not cut a live note or its tail",
           "[livenotes][inputs][realtime]")
{
    Fixture f;
    const auto context = [&]
    { return f.dispatcher.context().project()->edit().getTransport().getCurrentPlaybackContext(); };
    REQUIRE (context() == nullptr);
    const auto other = f.call ("track.create", {{"kind", "midi"}}).at ("track").at ("id").get<std::string>();
    f.call ("device.addEffect", {{"trackId", f.track}, {"pluginId", "delay"}});

    // The input, not the live note, allocates the playback context.
    const auto set = f.call ("track.setInput", {{"trackId", other}, {"midiInput", "all_midi_in"}});
    REQUIRE (set.at ("track").at ("input").at ("available") == true);
    REQUIRE (context() != nullptr);
    f.noteOn (60);
    f.requireSounding();

    SECTION ("a held note")
    {
        f.call ("track.setInput", {{"trackId", other}});
        pumpMessageLoop (100);
        CHECK (context() != nullptr);
        f.requireSounding();
        CHECK (f.noteOff (60));
    }
    SECTION ("the tail of a released note")
    {
        CHECK (f.noteOff (60));
        f.call ("track.setInput", {{"trackId", other}});
        CHECK (f.notes().count() == 0);
        pumpMessageLoop (250); // past the synth's release: only the delay's repeats are left
        CHECK (context() != nullptr);
        (void)f.tap.take();
        pumpMessageLoop (500);
        CHECK (f.tap.take() > silence);
    }
}

TEST_CASE ("T-125 review an offline render started while a live note is held does not contain it",
           "[livenotes][render][realtime]")
{
    Fixture f;
    const auto file = f.testEngine.tempDir().file ("render.wav").getFullPathName().toStdString();
    const auto renderedPeakDb = [&] (double start, double end)
    { return f.call ("project.render", {{"path", file}, {"start", start}, {"end", end}}).at ("peakDb").get<double>(); };
    constexpr double silentDb = -200.0; // project.render reports digital silence as -200
    // Tracktion runs the graph for half a second before the first rendered sample, which would swallow a leaked note.
    // The delay's repeats carry it into the file.
    f.call ("device.addEffect", {{"trackId", f.track}, {"pluginId", "delay"}});

    SECTION ("a track without clips") {}
    SECTION ("a track with a clip, which is rendered")
    {
        const auto clip =
            f.call ("clip.createMidi", {{"trackId", f.track}, {"start", 0}, {"length", 8}}).at ("clip").at ("id");
        f.call ("notes.add",
                {{"clipId", clip}, {"notes", json::array ({{{"pitch", 72}, {"start", 4}, {"length", 1}}})}});
        CHECK (renderedPeakDb (0, 8) > -40.0);
    }

    f.noteOn (60);
    f.requireSounding();
    CHECK (juce::exactlyEqual (renderedPeakDb (0, 2), silentDb));

    f.requireSounding(); // T-213: the render does not touch playback

    // A key press that no live graph has taken yet (the Edit is not attached to the device) is not taken by the
    // render's graph either.
    auto& edit = f.dispatcher.context().project()->edit();
    edit.getTransport().freePlaybackContext();
    REQUIRE (edit.getTransport().getCurrentPlaybackContext() == nullptr);
    const auto input = vibe::liveNoteInputs (f.testEngine.engine())
                           ->inputFor (edit, tracktion::EditItemID::fromString (juce::String (f.track)));
    REQUIRE (input != nullptr);
    REQUIRE (input->isHeld (60));
    input->noteOn (64, 100);
    CHECK (juce::exactlyEqual (renderedPeakDb (0, 2), silentDb));
    input->noteOff (64);

    // Detaching ended the sound; the client's key up is still fine, and live notes work again.
    CHECK (f.noteOff (60));
    f.requireSilent();
    f.noteOn (67);
    f.requireSounding();
    CHECK (f.noteOff (67));
}
