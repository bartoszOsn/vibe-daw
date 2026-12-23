// T-071: track inputs, arm and monitoring (track.setInput, track.setMonitor, track.setArmed).
// AC1: each command changes project.get as specified (one test case per command, with the test devices of T-069).
// AC2: with monitor "in" the test audio input is audible in the track's meter while the transport is stopped.
// Also: inputs that disappear with a device change, save/open (input and monitor saved, arm not), undo.

#include "support/AudioFixtures.h"
#include "support/TestEngine.h"
#include "vibe/EngineHost.h"
#include "vibe/audio/NullAudioDevice.h"
#include "vibe/audio/TestDevices.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/Project.h"
#include "vibe/model/Tracks.h"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <functional>
#include <string>
#include <utility>
#include <vector>

using nlohmann::json;
using vibe::AudioDeviceMode;
using vibe::commands::CommandDispatcher;
using vibe::commands::ErrorCode;

namespace
{
using Clock = std::chrono::steady_clock;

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

bool waitFor (const std::function<bool()>& condition, double timeoutSeconds = 10.0)
{
    const auto start = Clock::now();
    while (!condition())
    {
        if (std::chrono::duration<double> (Clock::now() - start).count() > timeoutSeconds)
            return false;
        vibe::test::pumpMessageLoop (10);
    }
    return true;
}

json call (CommandDispatcher& dispatcher, const std::string& method, const json& params = json::object())
{
    const auto result = dispatcher.dispatch (method, params);
    INFO (method << " " << params.dump() << " -> " << result.toJson().dump());
    REQUIRE (result.ok());
    return result.value();
}

json callExpectingError (CommandDispatcher& dispatcher, const std::string& method, const json& params,
                         ErrorCode expected)
{
    const auto result = dispatcher.dispatch (method, params);
    INFO (method << " " << params.dump() << " -> " << result.toJson().dump());
    REQUIRE_FALSE (result.ok());
    CHECK (result.error().code == expected);
    return result.error().data;
}

json trackOf (CommandDispatcher& dispatcher, const std::string& trackId)
{
    const auto project = call (dispatcher, "project.get"); // keep the result alive while iterating
    for (const auto& track : project.at ("tracks"))
        if (track.at ("id") == trackId)
            return track;
    FAIL ("no track " << trackId);
    return nullptr;
}

std::string createTrack (CommandDispatcher& dispatcher, const std::string& kind)
{
    return call (dispatcher, "track.create", {{"kind", kind}}).at ("track").at ("id").get<std::string>();
}

std::string pathOf (const juce::File& file)
{
    return file.getFullPathName().toStdString();
}

const json stereoPair = json::array ({"Test In 1", "Test In 2"});

/** Waits until the test MIDI input is listed (Tracktion builds its MIDI device list asynchronously). */
std::string waitForTestMidiInput (CommandDispatcher& dispatcher)
{
    const auto id = vibe::audio::testMidiInputDeviceId().toStdString();
    const auto listed = [&]
    {
        const auto list = call (dispatcher, "midi.listInputs");
        for (const auto& input : list.at ("inputs"))
            if (input.at ("id") == id)
                return true;
        return false;
    };
    REQUIRE (waitFor (listed));
    return id;
}

/** Peak (dBFS) of the track's meter now. */
double trackPeakDb (CommandDispatcher& dispatcher, const std::string& trackId)
{
    const auto meters = call (dispatcher, "mixer.getMeters");
    for (const auto& meter : meters.at ("tracks"))
        if (meter.at ("trackId") == trackId)
            return meter.at ("peakDb").get<double>();
    FAIL ("no meter for " << trackId);
    return 0.0;
}

/** True if the track's meter stays below `belowDb` for `holdSeconds` (the meter decays, so wait for it first). */
bool staysSilent (CommandDispatcher& dispatcher, const std::string& trackId, double belowDb, double holdSeconds = 0.5)
{
    if (!waitFor ([&] { return trackPeakDb (dispatcher, trackId) < belowDb; }, 10.0))
        return false;
    const auto start = Clock::now();
    while (std::chrono::duration<double> (Clock::now() - start).count() < holdSeconds)
    {
        if (trackPeakDb (dispatcher, trackId) >= belowDb)
            return false;
        vibe::test::pumpMessageLoop (20);
    }
    return true;
}
} // namespace

TEST_CASE ("T-071 AC1 track.setInput changes the track input in project.get", "[commands][tracks][inputs][testdevices]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    const vibe::test::TempDir settings;
    vibe::EngineHost host (hostOptions (settings, AudioDeviceMode::test));
    REQUIRE (host.audioDeviceError().empty());
    CommandDispatcher dispatcher (host.engine());
    call (dispatcher, "project.new");
    const auto audio = createTrack (dispatcher, "audio");
    const auto midi = createTrack (dispatcher, "midi");

    // A new track has no input.
    CHECK_FALSE (trackOf (dispatcher, audio).contains ("input"));
    CHECK_FALSE (trackOf (dispatcher, midi).contains ("input"));

    SECTION ("audio channels: a stereo pair and a mono channel, undoable")
    {
        const auto before = call (dispatcher, "project.get").dump();
        const auto set = call (dispatcher, "track.setInput", {{"trackId", audio}, {"audioChannels", stereoPair}});
        CHECK (set.at ("track").at ("input") == json ({{"audioChannels", stereoPair}, {"available", true}}));
        CHECK (trackOf (dispatcher, audio) == set.at ("track"));
        CHECK (call (dispatcher, "project.get").at ("dirty") == true);

        // While a track uses the pair as stereo, its channels alone are not available (Tracktion offers a pair
        // either as two mono inputs or as one stereo input).
        const auto mono = createTrack (dispatcher, "audio");
        const auto monoSet = call (dispatcher, "track.setInput", {{"trackId", mono}, {"audioChannels", {"Test In 1"}}});
        CHECK (monoSet.at ("track").at ("input") == json ({{"audioChannels", {"Test In 1"}}, {"available", false}}));
        call (dispatcher, "edit.undo"); // the mono input
        call (dispatcher, "edit.undo"); // the mono track

        call (dispatcher, "track.setInput", {{"trackId", audio}, {"audioChannels", {"Test In 2"}}});
        CHECK (trackOf (dispatcher, audio).at ("input") ==
               json ({{"audioChannels", {"Test In 2"}}, {"available", true}}));

        // The current input again: no undo step.
        const auto history = call (dispatcher, "edit.getHistory").dump();
        call (dispatcher, "track.setInput", {{"trackId", audio}, {"audioChannels", {"Test In 2"}}});
        CHECK (call (dispatcher, "edit.getHistory").dump() == history);

        CHECK (call (dispatcher, "edit.undo").at ("description") == "track.setInput");
        CHECK (trackOf (dispatcher, audio).at ("input").at ("audioChannels") == stereoPair);
        CHECK (call (dispatcher, "edit.undo").at ("description") == "track.setInput");
        CHECK (call (dispatcher, "project.get").dump() == before);
        CHECK (call (dispatcher, "edit.redo").at ("applied") == true);
        CHECK (trackOf (dispatcher, audio).at ("input").at ("audioChannels") == stereoPair);

        // Neither given: "No input".
        const auto cleared = call (dispatcher, "track.setInput", {{"trackId", audio}});
        CHECK_FALSE (cleared.at ("track").contains ("input"));
    }

    SECTION ("MIDI inputs: all_midi_in and the test MIDI input")
    {
        const auto testMidi = waitForTestMidiInput (dispatcher);
        call (dispatcher, "track.setInput", {{"trackId", midi}, {"midiInput", "all_midi_in"}});
        CHECK (trackOf (dispatcher, midi).at ("input").at ("midiInput") == "all_midi_in");
        const auto set = call (dispatcher, "track.setInput", {{"trackId", midi}, {"midiInput", testMidi}});
        CHECK (set.at ("track").at ("input") == json ({{"midiInput", testMidi}, {"available", true}}));

        // A disabled input stays chosen but is not available.
        call (dispatcher, "midi.setInputEnabled", {{"id", testMidi}, {"enabled", false}});
        CHECK (waitFor ([&] { return trackOf (dispatcher, midi).at ("input").at ("available") == false; }));
        call (dispatcher, "midi.setInputEnabled", {{"id", testMidi}, {"enabled", true}});
        CHECK (waitFor ([&] { return trackOf (dispatcher, midi).at ("input").at ("available") == true; }));
    }

    SECTION ("invalid inputs change nothing")
    {
        const auto before = call (dispatcher, "project.get").dump();
        const auto reversed = callExpectingError (dispatcher, "track.setInput",
                                                  {{"trackId", audio}, {"audioChannels", {"Test In 2", "Test In 1"}}},
                                                  ErrorCode::invalidParams);
        CHECK (reversed.at ("path") == "params.audioChannels");
        CHECK (reversed.at ("supported") == json ({{"Test In 1"}, {"Test In 2"}, stereoPair}));
        callExpectingError (dispatcher, "track.setInput", {{"trackId", audio}, {"audioChannels", {"Nope"}}},
                            ErrorCode::invalidParams);
        callExpectingError (dispatcher, "track.setInput", {{"trackId", audio}, {"midiInput", "all_midi_in"}},
                            ErrorCode::invalidParams);
        callExpectingError (dispatcher, "track.setInput", {{"trackId", midi}, {"audioChannels", {"Test In 1"}}},
                            ErrorCode::invalidParams);
        const auto unknownMidi =
            callExpectingError (dispatcher, "track.setInput", {{"trackId", midi}, {"midiInput", "no-such-input"}},
                                ErrorCode::invalidParams);
        CHECK (unknownMidi.at ("path") == "params.midiInput");
        CHECK (unknownMidi.at ("supported").at (0) == "all_midi_in");
        callExpectingError (dispatcher, "track.setInput",
                            {{"trackId", audio}, {"audioChannels", {"Test In 1"}}, {"midiInput", "all_midi_in"}},
                            ErrorCode::invalidParams);
        callExpectingError (dispatcher, "track.setInput", {{"trackId", "master"}}, ErrorCode::invalidParams);
        const auto ret = createTrack (dispatcher, "return");
        callExpectingError (dispatcher, "track.setInput", {{"trackId", ret}}, ErrorCode::invalidParams);
        callExpectingError (dispatcher, "track.setInput", {{"trackId", "12345"}}, ErrorCode::trackNotFound);
        call (dispatcher, "edit.undo"); // the return track
        CHECK (call (dispatcher, "project.get").dump() == before);
    }
}

TEST_CASE ("T-071 AC1 track.setMonitor changes the track monitor in project.get", "[commands][tracks][inputs]")
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher (testEngine.engine());
    call (dispatcher, "project.new");
    const auto audio = createTrack (dispatcher, "audio");
    const auto midi = createTrack (dispatcher, "midi");
    CHECK (trackOf (dispatcher, audio).at ("monitor") == "auto");
    CHECK (trackOf (dispatcher, midi).at ("monitor") == "auto");

    const auto before = call (dispatcher, "project.get").dump();
    const auto in = call (dispatcher, "track.setMonitor", {{"trackId", audio}, {"monitor", "in"}});
    CHECK (in.at ("track").at ("monitor") == "in");
    CHECK (trackOf (dispatcher, audio) == in.at ("track"));
    call (dispatcher, "track.setMonitor", {{"trackId", midi}, {"monitor", "off"}});
    CHECK (trackOf (dispatcher, midi).at ("monitor") == "off");
    CHECK (trackOf (dispatcher, audio).at ("monitor") == "in");

    // The current mode again: no undo step.
    const auto history = call (dispatcher, "edit.getHistory").dump();
    call (dispatcher, "track.setMonitor", {{"trackId", midi}, {"monitor", "off"}});
    CHECK (call (dispatcher, "edit.getHistory").dump() == history);

    CHECK (call (dispatcher, "edit.undo").at ("description") == "track.setMonitor");
    CHECK (call (dispatcher, "edit.undo").at ("description") == "track.setMonitor");
    CHECK (call (dispatcher, "project.get").dump() == before);

    callExpectingError (dispatcher, "track.setMonitor", {{"trackId", audio}, {"monitor", "loud"}},
                        ErrorCode::invalidParams);
    callExpectingError (dispatcher, "track.setMonitor", {{"trackId", "master"}, {"monitor", "in"}},
                        ErrorCode::invalidParams);
    const auto ret = createTrack (dispatcher, "return");
    CHECK (trackOf (dispatcher, ret).at ("monitor") == "auto");
    CHECK (trackOf (dispatcher, ret).at ("armed") == false);
    callExpectingError (dispatcher, "track.setMonitor", {{"trackId", ret}, {"monitor", "in"}},
                        ErrorCode::invalidParams);
}

TEST_CASE ("T-071 AC1 track.setArmed changes the track arm state in project.get, outside undo and the file",
           "[commands][tracks][inputs]")
{
    vibe::test::TestEngine testEngine; // no audio device: only MIDI inputs (all_midi_in) can be chosen
    const vibe::test::TempDir dir;
    CommandDispatcher dispatcher (testEngine.engine());
    call (dispatcher, "project.new");
    const auto midi = createTrack (dispatcher, "midi");
    const auto other = createTrack (dispatcher, "midi");
    CHECK (trackOf (dispatcher, midi).at ("armed") == false);

    // Arming needs an input.
    const auto noInput = callExpectingError (dispatcher, "track.setArmed", {{"trackId", midi}, {"armed", true}},
                                             ErrorCode::invalidParams);
    CHECK (noInput.at ("path") == "params.armed");

    call (dispatcher, "track.setInput", {{"trackId", midi}, {"midiInput", "all_midi_in"}});
    call (dispatcher, "track.setMonitor", {{"trackId", midi}, {"monitor", "in"}});
    const auto folder = dir.file ("armed.vibe");
    call (dispatcher, "project.save", {{"path", pathOf (folder)}});
    REQUIRE (call (dispatcher, "project.get").at ("dirty") == false);
    const auto history = call (dispatcher, "edit.getHistory");

    const auto armed = call (dispatcher, "track.setArmed", {{"trackId", midi}, {"armed", true}});
    CHECK (armed.at ("track").at ("armed") == true);
    CHECK (trackOf (dispatcher, midi) == armed.at ("track"));
    CHECK (trackOf (dispatcher, other).at ("armed") == false);

    // Not undoable: no undo step, not dirty, and undo leaves it armed.
    CHECK (call (dispatcher, "edit.getHistory") == history);
    CHECK (call (dispatcher, "project.get").at ("dirty") == false);
    CHECK (call (dispatcher, "edit.undo").at ("description") == "track.setMonitor");
    CHECK (trackOf (dispatcher, midi).at ("armed") == true);
    CHECK (call (dispatcher, "edit.redo").at ("applied") == true);

    // Not saved: the file has no arm state; an opened project starts unarmed with input and monitor kept.
    call (dispatcher, "project.save", {{"path", pathOf (folder)}});
    const auto saved = folder.getChildFile ("project.tracktionedit").loadFileAsString();
    CHECK_FALSE (saved.contains ("vibeArmed"));
    CHECK_FALSE (saved.contains ("INPUTDEVICES"));
    call (dispatcher, "project.open", {{"path", pathOf (folder)}});
    const auto reopened = trackOf (dispatcher, midi);
    CHECK (reopened.at ("armed") == false);
    CHECK (reopened.at ("monitor") == "in");
    CHECK (reopened.at ("input").at ("midiInput") == "all_midi_in");

    // Disarm; "No input" disarms too.
    call (dispatcher, "track.setArmed", {{"trackId", midi}, {"armed", true}});
    CHECK (call (dispatcher, "track.setArmed", {{"trackId", midi}, {"armed", false}}).at ("track").at ("armed") ==
           false);
    call (dispatcher, "track.setArmed", {{"trackId", midi}, {"armed", true}});
    CHECK (call (dispatcher, "track.setInput", {{"trackId", midi}}).at ("track").at ("armed") == false);

    // track.setArmed cannot be batched (not undoable).
    callExpectingError (
        dispatcher, "edit.batch",
        {{"commands", {{{"method", "track.setArmed"}, {"params", {{"trackId", other}, {"armed", true}}}}}}},
        ErrorCode::invalidParams);
    callExpectingError (dispatcher, "track.setArmed", {{"trackId", "master"}, {"armed", true}},
                        ErrorCode::invalidParams);
    callExpectingError (dispatcher, "track.setArmed", {{"trackId", "999999"}, {"armed", true}},
                        ErrorCode::trackNotFound);
}

TEST_CASE ("T-071 an input that disappears with a device change is kept and comes back",
           "[commands][tracks][inputs][testdevices]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    const vibe::test::TempDir settings;
    vibe::EngineHost host (hostOptions (settings, AudioDeviceMode::test));
    REQUIRE (host.audioDeviceError().empty());
    CommandDispatcher dispatcher (host.engine());
    call (dispatcher, "project.new");
    const auto audio = createTrack (dispatcher, "audio");
    call (dispatcher, "track.setInput", {{"trackId", audio}, {"audioChannels", stereoPair}});
    call (dispatcher, "track.setArmed", {{"trackId", audio}, {"armed", true}});

    const auto assignedTo = [&] (const std::string& trackId)
    {
        auto& edit = dispatcher.context().project()->edit();
        auto* track = vibe::model::findAudioTrack (edit, trackId);
        return track != nullptr && !edit.getEditInputDevices().getDevicesForTargetTrack (*track).isEmpty();
    };
    CHECK (waitFor ([&] { return assignedTo (audio); }));

    // "Vibe Null" has no inputs: the choice and the arm stay, the input is unavailable and unassigned.
    call (dispatcher, "audio.setDevice", {{"type", vibe::audio::nullDeviceTypeName}});
    CHECK (waitFor ([&] { return trackOf (dispatcher, audio).at ("input").at ("available") == false; }));
    const auto gone = trackOf (dispatcher, audio);
    CHECK (gone.at ("input").at ("audioChannels") == stereoPair);
    CHECK (gone.at ("armed") == true);
    CHECK (waitFor ([&] { return !assignedTo (audio); }));

    // A new choice needs channels of the open device.
    const auto none = callExpectingError (
        dispatcher, "track.setInput", {{"trackId", audio}, {"audioChannels", {"Test In 1"}}}, ErrorCode::invalidParams);
    CHECK (none.at ("supported") == json::array());

    // Back on the test device the input works again.
    call (dispatcher, "audio.setDevice", {{"type", vibe::audio::testDeviceTypeName}});
    CHECK (waitFor ([&] { return trackOf (dispatcher, audio).at ("input").at ("available") == true; }));
    CHECK (waitFor ([&] { return assignedTo (audio); }));
}

TEST_CASE ("T-071 AC2 with monitor in the test audio input is audible in the track meter while stopped",
           "[commands][tracks][inputs][realtime][testdevices]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    const vibe::test::TempDir settings;
    const vibe::test::TempDir files;
    // 1 s of 440 Hz at -6 dBFS in both channels, looped by the test device.
    const auto wav = files.file ("input.wav");
    REQUIRE (vibe::test::writeSineWav (wav, 1.0, 440.0, 48000.0, 2));
    vibe::EngineHost host (hostOptions (settings, AudioDeviceMode::test, wav));
    REQUIRE (host.audioDeviceError().empty());
    CommandDispatcher dispatcher (host.engine());
    call (dispatcher, "project.new");
    const auto monitored = createTrack (dispatcher, "audio");
    const auto quiet = createTrack (dispatcher, "audio");

    call (dispatcher, "track.setInput", {{"trackId", monitored}, {"audioChannels", stereoPair}});
    call (dispatcher, "track.setInput", {{"trackId", quiet}, {"audioChannels", stereoPair}});
    REQUIRE (call (dispatcher, "transport.get").at ("playing") == false);

    // Monitor "auto" without arm: not heard.
    CHECK (staysSilent (dispatcher, monitored, -100.0));

    // Monitor "in": heard while stopped, at the input level (-6 dBFS through a 0 dB fader).
    call (dispatcher, "track.setMonitor", {{"trackId", monitored}, {"monitor", "in"}});
    CHECK (waitFor ([&] { return trackPeakDb (dispatcher, monitored) > -7.0; }));
    CHECK (trackPeakDb (dispatcher, monitored) < -5.0);
    CHECK (call (dispatcher, "transport.get").at ("playing") == false);
    CHECK (staysSilent (dispatcher, quiet, -100.0)); // the other track using the input does not monitor it

    // Monitor "auto" + armed: heard; disarmed: silent again.
    call (dispatcher, "track.setArmed", {{"trackId", quiet}, {"armed", true}});
    CHECK (waitFor ([&] { return trackPeakDb (dispatcher, quiet) > -7.0; }));
    call (dispatcher, "track.setArmed", {{"trackId", quiet}, {"armed", false}});
    CHECK (staysSilent (dispatcher, quiet, -100.0));

    // Monitor "off": silent; undo brings "in" back.
    call (dispatcher, "track.setMonitor", {{"trackId", monitored}, {"monitor", "off"}});
    CHECK (staysSilent (dispatcher, monitored, -100.0));
    call (dispatcher, "edit.undo");
    CHECK (waitFor ([&] { return trackPeakDb (dispatcher, monitored) > -7.0; }));

    // An offline render detaches the Edit from the device; monitoring continues afterwards.
    call (dispatcher, "project.render", {{"path", pathOf (files.file ("render.wav"))}, {"start", 0}, {"end", 1}});
    CHECK (staysSilent (dispatcher, quiet, -100.0));
    CHECK (waitFor ([&] { return trackPeakDb (dispatcher, monitored) > -7.0; }));
}

namespace
{
/** True if the track's ValueTree still holds the runtime arm property (TrackInputSync removes it without input). */
bool hasArmProperty (CommandDispatcher& dispatcher, const std::string& trackId)
{
    auto* track = vibe::model::findAudioTrack (dispatcher.context().project()->edit(), trackId);
    REQUIRE (track != nullptr);
    return track->state.hasProperty ("vibeArmed");
}
} // namespace

TEST_CASE ("T-071 review a track is never armed without an input, also after undo and redo",
           "[commands][tracks][inputs]")
{
    vibe::test::TestEngine testEngine; // no audio device: all_midi_in is always a valid input
    CommandDispatcher dispatcher (testEngine.engine());
    call (dispatcher, "project.new");
    const auto midi = createTrack (dispatcher, "midi");

    SECTION ("undo of the track.setInput that gave an armed track its input")
    {
        call (dispatcher, "track.setInput", {{"trackId", midi}, {"midiInput", "all_midi_in"}});
        call (dispatcher, "track.setArmed", {{"trackId", midi}, {"armed", true}});
        REQUIRE (trackOf (dispatcher, midi).at ("armed") == true);

        CHECK (call (dispatcher, "edit.undo").at ("description") == "track.setInput");
        const auto undone = trackOf (dispatcher, midi);
        CHECK_FALSE (undone.contains ("input"));
        CHECK (undone.at ("armed") == false);
        CHECK (waitFor ([&] { return !hasArmProperty (dispatcher, midi); }));

        // Redo brings the input back, not the arm (arm is not undoable).
        CHECK (call (dispatcher, "edit.redo").at ("applied") == true);
        const auto redone = trackOf (dispatcher, midi);
        CHECK (redone.at ("input").at ("midiInput") == "all_midi_in");
        CHECK (redone.at ("armed") == false);
    }

    SECTION ("redo of a track.setInput to \"No input\" on an armed track")
    {
        call (dispatcher, "track.setInput", {{"trackId", midi}, {"midiInput", "all_midi_in"}});
        call (dispatcher, "track.setInput", {{"trackId", midi}}); // "No input"
        call (dispatcher, "edit.undo");                           // the input is back
        call (dispatcher, "track.setArmed", {{"trackId", midi}, {"armed", true}});
        REQUIRE (trackOf (dispatcher, midi).at ("armed") == true);

        CHECK (call (dispatcher, "edit.redo").at ("applied") == true);
        const auto redone = trackOf (dispatcher, midi);
        CHECK_FALSE (redone.contains ("input"));
        CHECK (redone.at ("armed") == false);
        CHECK (waitFor ([&] { return !hasArmProperty (dispatcher, midi); }));
        call (dispatcher, "edit.undo");
        CHECK (trackOf (dispatcher, midi).at ("armed") == false);
    }

    SECTION ("undo of a whole batch that set the input, with the track armed meanwhile")
    {
        call (dispatcher, "edit.batch",
              {{"commands",
                {{{"method", "track.setInput"}, {"params", {{"trackId", midi}, {"midiInput", "all_midi_in"}}}},
                 {{"method", "track.setMonitor"}, {"params", {{"trackId", midi}, {"monitor", "in"}}}}}}});
        call (dispatcher, "track.setArmed", {{"trackId", midi}, {"armed", true}});
        call (dispatcher, "edit.undo");
        const auto undone = trackOf (dispatcher, midi);
        CHECK_FALSE (undone.contains ("input"));
        CHECK (undone.at ("armed") == false);
    }

    SECTION ("undo of deleting an armed track brings it back with its input")
    {
        call (dispatcher, "track.setInput", {{"trackId", midi}, {"midiInput", "all_midi_in"}});
        call (dispatcher, "track.setArmed", {{"trackId", midi}, {"armed", true}});
        call (dispatcher, "track.delete", {{"trackId", midi}});
        call (dispatcher, "edit.undo");
        // The restored track has its input again, so its (restored) arm state is consistent.
        const auto back = trackOf (dispatcher, midi);
        CHECK (back.at ("input").at ("midiInput") == "all_midi_in");
        CHECK (back.at ("armed") == true);
    }
}

TEST_CASE ("T-071 review the playback context allocated for monitoring is freed when no input is left",
           "[commands][tracks][inputs][testdevices]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    const vibe::test::TempDir settings;
    vibe::EngineHost host (hostOptions (settings, AudioDeviceMode::test));
    REQUIRE (host.audioDeviceError().empty());
    CommandDispatcher dispatcher (host.engine());
    call (dispatcher, "project.new");
    const auto audio = createTrack (dispatcher, "audio");
    const auto context = [&]
    { return dispatcher.context().project()->edit().getTransport().getCurrentPlaybackContext(); };
    REQUIRE (waitFor ([&] { return context() == nullptr; }, 1.0));

    // An available input attaches the Edit to the device while stopped; "No input" detaches it again.
    call (dispatcher, "track.setInput", {{"trackId", audio}, {"audioChannels", stereoPair}});
    CHECK (context() != nullptr);
    call (dispatcher, "track.setInput", {{"trackId", audio}});
    CHECK (waitFor ([&] { return context() == nullptr; }));

    // Undo gives the input back (allocated again), undo of the whole input removes it (freed again).
    call (dispatcher, "edit.undo");
    CHECK (waitFor ([&] { return context() != nullptr; }));
    call (dispatcher, "edit.undo");
    CHECK (waitFor ([&] { return context() == nullptr; }));

    // While playing, removing the last input keeps the context (playback uses it), and playback goes on.
    call (dispatcher, "track.setInput", {{"trackId", audio}, {"audioChannels", stereoPair}});
    REQUIRE (call (dispatcher, "transport.play").at ("playing") == true);
    call (dispatcher, "track.setInput", {{"trackId", audio}});
    vibe::test::pumpMessageLoop (200);
    CHECK (context() != nullptr);
    CHECK (call (dispatcher, "transport.get").at ("playing") == true);
    call (dispatcher, "transport.stop");
    vibe::test::pumpMessageLoop (100);
    CHECK (call (dispatcher, "transport.get").at ("playing") == false);
}

TEST_CASE ("T-071 review input, monitor and arm changes of another track keep playback running",
           "[commands][tracks][inputs][realtime][testdevices]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    const vibe::test::TempDir settings;
    const vibe::test::TempDir files;
    const auto wav = files.file ("input.wav");
    REQUIRE (vibe::test::writeSineWav (wav, 1.0, 440.0, 48000.0, 2));
    vibe::EngineHost host (hostOptions (settings, AudioDeviceMode::test, wav));
    REQUIRE (host.audioDeviceError().empty());
    CommandDispatcher dispatcher (host.engine());
    call (dispatcher, "project.new");
    const auto playing = createTrack (dispatcher, "audio");
    const auto other = createTrack (dispatcher, "audio");
    call (dispatcher, "track.setInput", {{"trackId", playing}, {"audioChannels", stereoPair}});
    call (dispatcher, "track.setMonitor", {{"trackId", playing}, {"monitor", "in"}});

    REQUIRE (call (dispatcher, "transport.play").at ("playing") == true);
    const auto position = [&] { return call (dispatcher, "transport.get").at ("positionSeconds").get<double>(); };
    REQUIRE (waitFor ([&] { return position() > 0.05; }));
    REQUIRE (waitFor ([&] { return trackPeakDb (dispatcher, playing) > -7.0; }));

    // Each change rebuilds the playback graph; the transport keeps playing, the play head keeps moving forward
    // (no jump back to the start) and the monitored track stays audible.
    const std::vector<std::pair<std::string, json>> changes{
        {"track.setInput", {{"trackId", other}, {"audioChannels", stereoPair}}},
        {"track.setArmed", {{"trackId", other}, {"armed", true}}},
        {"track.setMonitor", {{"trackId", other}, {"monitor", "in"}}},
        {"track.setMonitor", {{"trackId", other}, {"monitor", "auto"}}},
        {"track.setArmed", {{"trackId", other}, {"armed", false}}},
        {"track.setInput", {{"trackId", other}, {"audioChannels", {"Test In 1"}}}},
        {"track.setInput", {{"trackId", other}}},
    };
    for (const auto& [method, params] : changes)
    {
        INFO (method << " " << params.dump());
        const auto before = position();
        call (dispatcher, method, params);
        CHECK (waitFor ([&] { return position() > before + 0.05; }));
        CHECK (call (dispatcher, "transport.get").at ("playing") == true);
        CHECK (waitFor ([&] { return trackPeakDb (dispatcher, playing) > -7.0; }));
    }
    call (dispatcher, "transport.stop");
}
