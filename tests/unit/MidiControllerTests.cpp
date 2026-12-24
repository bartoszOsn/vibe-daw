// T-190: transport buttons of MIDI keyboards (audio::TransportButtonParser, audio::MidiControllers, RpcServer).
// AC1: play, stop and record of MCU, HUI, MMC and MIDI start/stop do the same as the UI buttons.
// AC2: button notes of a control port neither sound nor get recorded; the same notes of a normal port do both.
// AC3: which ports are recognised as control ports, and the switch (midi.setInputController), across a restart.
// AC4: the MIDI thread neither allocates nor waits; unplugging while playing is safe.
// Also: button lights, one press sent twice, a port that cannot be opened.

#include "support/AllocationCounter.h"
#include "support/TestEngine.h"
#include "vibe/EngineHost.h"
#include "vibe/audio/MidiControllers.h"
#include "vibe/audio/TestDevices.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/Project.h"
#include "vibe/rpc/RpcServer.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <functional>
#include <optional>
#include <string>
#include <thread>
#include <vector>

using nlohmann::json;
using vibe::audio::ControlProtocol;
using vibe::audio::isControlPortName;
using vibe::audio::TransportButton;
using vibe::audio::TransportButtonParser;
using vibe::commands::CommandDispatcher;

namespace
{
using Bytes = std::vector<std::uint8_t>;

constexpr const char* arturiaPort = "KeyLab Essential 88 mk3 MCU/HUI";
constexpr const char* windowsPort = "MIDIIN2 (KeyLab Essential 88 mk"; // as Windows cuts it: 31 characters

bool waitFor (const std::function<bool()>& condition, double timeoutSeconds = 10.0)
{
    const auto start = std::chrono::steady_clock::now();
    while (!condition())
    {
        if (std::chrono::duration<double> (std::chrono::steady_clock::now() - start).count() > timeoutSeconds)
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

/** The press and release messages of each button in one protocol, as a keyboard sends them. */
struct Buttons
{
    const char* name;
    std::vector<Bytes> play;
    std::vector<Bytes> stop;
    std::vector<Bytes> record;
};

std::vector<Buttons> allProtocols()
{
    const auto mackie = [] (std::uint8_t note) { return std::vector<Bytes>{{0x90, note, 0x7F}, {0x90, note, 0x00}}; };
    const auto hui = [] (int port)
    {
        const auto number = static_cast<std::uint8_t> (port);
        return std::vector<Bytes>{{0xB0, 0x0F, 0x0E},
                                  {0xB0, 0x2F, static_cast<std::uint8_t> (0x40 + number)},
                                  {0xB0, 0x0F, 0x0E},
                                  {0xB0, 0x2F, number}};
    };
    const auto mmc = [] (std::uint8_t command) { return std::vector<Bytes>{{0xF0, 0x7F, 0x7F, 0x06, command, 0xF7}}; };
    return {{"MCU", mackie (94), mackie (93), mackie (95)},
            {"HUI", hui (4), hui (3), hui (5)},
            {"MMC", mmc (0x02), mmc (0x01), mmc (0x06)},
            {"MIDI real-time", {{0xFA}}, {{0xFC}}, {}}}; // real-time has no record message
}

/** A test-device engine with an RPC server (it runs the buttons' commands) and the given further MIDI ports. */
struct ControllerRig
{
    explicit ControllerRig (std::vector<std::string> ports, std::shared_ptr<vibe::test::TempDir> settingsToUse = {})
        : settings (settingsToUse != nullptr ? std::move (settingsToUse) : std::make_shared<vibe::test::TempDir>())
        , portNames (std::move (ports))
        , host (options())
        , dispatcher (host.engine())
        , server (dispatcher, vibe::rpc::RpcServerOptions{0})
    {
        REQUIRE (host.audioDeviceError().empty());
        call (dispatcher, "project.new");
        const auto error = server.start();
        REQUIRE_FALSE (error.has_value());
        for (const auto& name : portNames)
            REQUIRE (waitFor ([&] { return !input (name).is_null(); }));
        settle();
    }

    vibe::EngineHostOptions options() const
    {
        vibe::EngineHostOptions result;
        result.applicationName = "VibeDAWTests";
        result.settingsDirectory = settings->path();
        result.audioDevice = vibe::AudioDeviceMode::test;
        result.testMidiPorts = portNames;
        return result;
    }

    /** Lets Tracktion's pending device-list updates finish: a rebuild ends a recording. */
    void settle()
    {
        vibe::test::pumpMessageLoop (100);
        host.engine().getDeviceManager().dispatchPendingUpdates();
    }

    vibe::audio::TestMidiInput& midi() { return host.testDevices()->midiInput(); }

    /** The entry of midi.listInputs, null if the port is not there. */
    json input (const std::string& name)
    {
        const auto list = call (dispatcher, "midi.listInputs");
        for (const auto& entry : list.at ("inputs"))
            if (entry.at ("name") == name)
                return entry;
        return nullptr;
    }

    static std::string idOf (const std::string& name)
    {
        return vibe::audio::testMidiInputDeviceId (name).toStdString();
    }

    void send (const std::string& port, const std::vector<Bytes>& messages)
    {
        std::vector<vibe::audio::TestMidiEvent> events;
        for (const auto& bytes : messages)
        {
            vibe::audio::TestMidiEvent event;
            std::copy (bytes.begin(), bytes.end(), event.bytes.begin());
            event.size = static_cast<int> (bytes.size());
            events.push_back (event);
        }
        const auto before = midi().deliveredCount();
        const auto result = midi().inject (events, true, port);
        INFO (result.error);
        REQUIRE (result.error.empty());
        REQUIRE (waitFor ([&] { return midi().deliveredCount() >= before + messages.size(); }));
    }

    json transport() { return call (dispatcher, "transport.get"); }
    bool playing() { return transport().at ("playing").get<bool>(); }
    double position() { return transport().at ("position").get<double>(); }
    bool recording() { return transport().at ("recording").at ("active").get<bool>(); }

    std::string midiTrack (const std::string& inputId)
    {
        const auto id = call (dispatcher, "track.create", {{"kind", "midi"}}).at ("track").at ("id").get<std::string>();
        call (dispatcher, "track.setInput", {{"trackId", id}, {"midiInput", inputId}});
        call (dispatcher, "track.setArmed", {{"trackId", id}, {"armed", true}});
        return id;
    }

    /** Pitches in the first clip of the track. */
    std::vector<int> recordedPitches (const std::string& trackId)
    {
        const auto project = call (dispatcher, "project.get");
        for (const auto& track : project.at ("tracks"))
        {
            if (track.at ("id") != trackId)
                continue;
            REQUIRE (track.at ("clips").size() == 1);
            const auto notes = call (dispatcher, "notes.list", {{"clipId", track.at ("clips")[0].at ("id")}});
            std::vector<int> pitches;
            for (const auto& note : notes.at ("notes"))
                pitches.push_back (note.at ("pitch").get<int>());
            return pitches;
        }
        FAIL ("no track " << trackId);
        return {};
    }

    double peakDb (const std::string& trackId)
    {
        const auto meters = call (dispatcher, "mixer.getMeters");
        for (const auto& meter : meters.at ("tracks"))
            if (meter.at ("trackId") == trackId)
                return meter.at ("peakDb").get<double>();
        FAIL ("no meter of " << trackId);
        return 0.0;
    }

    juce::ScopedJuceInitialiser_GUI juceInit;
    std::shared_ptr<vibe::test::TempDir> settings;
    std::vector<std::string> portNames;
    vibe::EngineHost host;
    CommandDispatcher dispatcher;
    vibe::rpc::RpcServer server;
};

std::optional<vibe::audio::TransportButtonPress> parse (TransportButtonParser& parser, const Bytes& bytes)
{
    return parser.parse (bytes);
}
} // namespace

TEST_CASE ("T-190 AC1 play, stop and record of every protocol do the same as the UI buttons",
           "[midi][controllers][testdevices]")
{
    const auto protocols = allProtocols();
    const auto& buttons = protocols[GENERATE_COPY (range (std::size_t{0}, protocols.size()))];
    INFO (buttons.name);
    ControllerRig rig ({arturiaPort});
    const auto testMidi = ControllerRig::idOf (vibe::audio::testMidiInputName);

    // Play from beat 2, pause (the playhead stays), play again, stop (back to that start), stop again (beat 0).
    call (rig.dispatcher, "transport.setPosition", {{"position", 2.0}});
    rig.send (arturiaPort, buttons.play);
    REQUIRE (waitFor ([&] { return rig.playing() && rig.position() > 2.5; }));
    rig.send (arturiaPort, buttons.play);
    REQUIRE (waitFor ([&] { return !rig.playing(); }));
    const auto paused = rig.position();
    CHECK (paused > 2.5);
    rig.send (arturiaPort, buttons.play);
    REQUIRE (waitFor ([&] { return rig.playing() && rig.position() > paused + 0.3; }));
    rig.send (arturiaPort, buttons.stop);
    REQUIRE (waitFor ([&] { return !rig.playing(); }));
    CHECK (std::abs (rig.position() - paused) < 0.01);
    rig.send (arturiaPort, buttons.stop);
    CHECK (waitFor ([&] { return rig.position() < 1.0e-9; }));
    CHECK_FALSE (rig.playing());

    if (buttons.record.empty())
        return;

    // Record without an armed track is refused, as the UI's button is; nothing else happens.
    const auto historyBefore = call (rig.dispatcher, "edit.getHistory");
    rig.send (arturiaPort, buttons.record);
    vibe::test::pumpMessageLoop (200);
    CHECK_FALSE (rig.playing());
    CHECK_FALSE (rig.recording());
    CHECK (call (rig.dispatcher, "edit.getHistory") == historyBefore);

    // With an armed track: record, and record again ends the take with the playhead at its end. One undo step.
    const auto track = rig.midiTrack (testMidi);
    rig.settle();
    rig.send (arturiaPort, buttons.record);
    REQUIRE (waitFor ([&] { return rig.recording() && rig.position() > 0.5; }));
    rig.send (arturiaPort, buttons.record);
    REQUIRE (waitFor ([&] { return !rig.recording(); }));
    CHECK_FALSE (rig.playing());
    CHECK (rig.position() > 0.5);
    CHECK (rig.recordedPitches (track).empty()); // the clip exists, the button is not in it
    CHECK (call (rig.dispatcher, "edit.undo").at ("description") == "transport.record");

    // Stop ends a take too, and returns to where it started.
    call (rig.dispatcher, "transport.setPosition", {{"position", 1.0}});
    rig.send (arturiaPort, buttons.record);
    REQUIRE (waitFor ([&] { return rig.recording() && rig.position() > 1.5; }));
    rig.send (arturiaPort, buttons.stop);
    REQUIRE (waitFor ([&] { return !rig.recording(); }));
    CHECK (std::abs (rig.position() - 1.0) < 0.01);
    CHECK (rig.recordedPitches (track).empty());
}

TEST_CASE ("T-190 AC1 the parser acts on presses only and reads MCU and HUI on control ports only",
           "[midi][controllers]")
{
    TransportButtonParser control (true);
    TransportButtonParser normal (false);

    CHECK (parse (control, {0x90, 94, 127})->button == TransportButton::playPause);
    CHECK_FALSE (parse (control, {0x90, 94, 0}));
    CHECK_FALSE (parse (control, {0x80, 94, 64}));
    CHECK_FALSE (parse (control, {0x91, 94, 127})); // channel 2
    CHECK_FALSE (parse (control, {0x90, 91, 127})); // rewind and forward are not mapped
    CHECK_FALSE (parse (control, {0x90, 92, 127}));

    CHECK_FALSE (parse (control, {0xB0, 0x2F, 0x44})); // no zone selected yet
    CHECK_FALSE (parse (control, {0xB0, 0x0F, 0x01})); // another zone
    CHECK_FALSE (parse (control, {0xB0, 0x2F, 0x44}));
    CHECK_FALSE (parse (control, {0xB0, 0x0F, 0x0E}));
    CHECK (parse (control, {0xB0, 0x2F, 0x44})->button == TransportButton::playPause);
    CHECK_FALSE (parse (control, {0xB0, 0x2F, 0x04}));

    for (int note = 91; note <= 95; ++note)
        CHECK_FALSE (parse (normal, {0x90, static_cast<std::uint8_t> (note), 127}));
    CHECK_FALSE (parse (normal, {0xB0, 0x0F, 0x0E}));
    CHECK_FALSE (parse (normal, {0xB0, 0x2F, 0x44}));

    CHECK (parse (normal, {0xF0, 0x7F, 0x00, 0x06, 0x03, 0xF7})->button == TransportButton::playPause);
    CHECK (parse (normal, {0xF0, 0x7F, 0x7F, 0x06, 0x09, 0xF7})->button == TransportButton::playPause);
    CHECK (parse (normal, {0xF0, 0x7F, 0x7F, 0x06, 0x07, 0xF7})->button == TransportButton::recordExit);
    // Start and continue: the play/pause button of a controller, but only a start from a normal input.
    CHECK (parse (normal, {0xFA})->button == TransportButton::start);
    CHECK (parse (normal, {0xFB})->button == TransportButton::start);
    CHECK (parse (control, {0xFA})->button == TransportButton::playPause);
    CHECK (parse (control, {0xFB})->button == TransportButton::playPause);
    CHECK_FALSE (parse (normal, {0xF8}));                               // clock
    CHECK_FALSE (parse (normal, {0xF0, 0x7E, 0x7F, 0x06, 0x01, 0xF7})); // identity request, not MMC
    CHECK_FALSE (parse (normal, {0xF0, 0x7F, 0x7F, 0x06}));             // cut off
    CHECK_FALSE (parse (normal, {}));

    // The bytes agree with JUCE's MIDI messages.
    const auto juceButton = [&] (const juce::MidiMessage& message)
    { return normal.parse (std::span (message.getRawData(), static_cast<std::size_t> (message.getRawDataSize()))); };
    using Mmc = juce::MidiMessage;
    CHECK (juceButton (Mmc::midiMachineControlCommand (Mmc::mmc_stop))->button == TransportButton::stop);
    CHECK (juceButton (Mmc::midiMachineControlCommand (Mmc::mmc_play))->button == TransportButton::playPause);
    CHECK (juceButton (Mmc::midiMachineControlCommand (Mmc::mmc_recordStart))->button == TransportButton::record);
    CHECK (juceButton (Mmc::midiStart())->button == TransportButton::start);
    CHECK (juceButton (Mmc::midiContinue())->button == TransportButton::start);
    CHECK (juceButton (Mmc::midiStop())->button == TransportButton::stop);
}

TEST_CASE ("T-190 AC1 MMC and MIDI start/stop also work from the notes port, one press sent twice counts once",
           "[midi][controllers][testdevices]")
{
    ControllerRig rig ({arturiaPort});
    const std::string notesPort = vibe::audio::testMidiInputName;
    REQUIRE (rig.input (notesPort).at ("controller") == false);

    rig.send (notesPort, {{0xF0, 0x7F, 0x7F, 0x06, 0x02, 0xF7}});
    REQUIRE (waitFor ([&] { return rig.playing(); }));
    vibe::test::pumpMessageLoop (200);

    // The keyboard sends its button as MMC and as MIDI start on the notes port, and as MCU on the control port.
    rig.send (notesPort, {{0xF0, 0x7F, 0x7F, 0x06, 0x02, 0xF7}, {0xFA}});
    rig.send (arturiaPort, {{0x90, 94, 127}, {0x90, 94, 0}});
    vibe::test::pumpMessageLoop (200);
    CHECK_FALSE (rig.playing()); // one press: paused, not paused and started again

    // The start arrives first: stopped, it starts playback and the button does not pause it again ...
    rig.send (notesPort, {{0xFA}});
    rig.send (arturiaPort, {{0x90, 94, 127}, {0x90, 94, 0}});
    vibe::test::pumpMessageLoop (300);
    CHECK (rig.playing());
    // ... and while playing it does nothing, so the button pauses.
    rig.send (notesPort, {{0xFA}});
    rig.send (arturiaPort, {{0x90, 94, 127}, {0x90, 94, 0}});
    vibe::test::pumpMessageLoop (300);
    CHECK_FALSE (rig.playing());
}

TEST_CASE ("T-190 AC1 MIDI start and continue from a normal input only start playback and never end a take",
           "[midi][controllers][testdevices]")
{
    const std::uint8_t message = GENERATE (std::uint8_t{0xFA}, std::uint8_t{0xFB});
    ControllerRig rig ({arturiaPort});
    const std::string notesPort = vibe::audio::testMidiInputName;

    // Plain playback: the first one starts it, a second one changes nothing, stop returns to the start.
    call (rig.dispatcher, "transport.setPosition", {{"position", 1.0}});
    rig.send (notesPort, {{message}});
    REQUIRE (waitFor ([&] { return rig.playing() && rig.position() > 1.3; }));
    rig.send (notesPort, {{message}});
    vibe::test::pumpMessageLoop (200);
    CHECK (rig.playing());
    CHECK (rig.position() > 1.3);
    rig.send (notesPort, {{0xFC}});
    REQUIRE (waitFor ([&] { return !rig.playing(); }));
    CHECK (std::abs (rig.position() - 1.0) < 0.01);

    // Recording a drum machine that is started during the take: the notes after its start message are recorded.
    const auto track = rig.midiTrack (ControllerRig::idOf (notesPort));
    rig.settle();
    call (rig.dispatcher, "transport.record");
    REQUIRE (waitFor ([&] { return rig.recording() && rig.position() > 1.2; }));
    rig.send (notesPort, {{message}, {0x90, 36, 100}});
    vibe::test::pumpMessageLoop (200);
    CHECK (rig.recording());
    rig.send (notesPort, {{0x80, 36, 0}, {0x90, 38, 100}});
    vibe::test::pumpMessageLoop (200);
    rig.send (notesPort, {{0x80, 38, 0}});
    vibe::test::pumpMessageLoop (100);
    REQUIRE (rig.recording());
    rig.send (notesPort, {{0xFC}}); // stop acts like the Stop button
    REQUIRE (waitFor ([&] { return !rig.recording(); }));
    CHECK_FALSE (rig.playing());
    CHECK (rig.recordedPitches (track) == std::vector<int>{36, 38});
}

TEST_CASE ("T-190 AC2 button notes of a control port neither sound nor get recorded, notes 91-95 of a keyboard do",
           "[midi][controllers][testdevices]")
{
    ControllerRig rig ({arturiaPort});
    const std::string notesPort = vibe::audio::testMidiInputName;
    // An All-inputs track, and one that names the control port itself.
    const auto all = rig.midiTrack ("all_midi_in");
    const auto keys = rig.midiTrack (ControllerRig::idOf (notesPort));
    const auto direct = rig.midiTrack (ControllerRig::idOf (arturiaPort));
    for (const auto& track : {all, keys, direct})
        call (rig.dispatcher, "device.addInstrument", {{"trackId", track}});
    rig.settle();
    {
        const auto project = call (rig.dispatcher, "project.get");
        for (const auto& track : project.at ("tracks"))
            if (track.at ("id") == direct)
                CHECK (track.at ("input").at ("available") == false);
    }

    std::vector<Bytes> pressed;
    std::vector<Bytes> released;
    std::vector<Bytes> controlNotes; // buttons without a function (rewind, forward), so the transport is left alone
    for (std::uint8_t note = 91; note <= 95; ++note)
    {
        pressed.push_back ({0x90, note, 127});
        released.push_back ({0x90, note, 0});
        if (note <= 92)
            controlNotes.insert (controlNotes.end(), {{0x90, note, 127}, {0x90, note, 0}});
    }

    // Not audible from the control port ...
    rig.send (arturiaPort, controlNotes);
    vibe::test::pumpMessageLoop (300);
    for (const auto& track : {all, keys, direct})
        CHECK (rig.peakDb (track) < -100.0);

    // ... nor recorded, while the same notes of the keyboard port sound and are recorded.
    rig.send (arturiaPort, {{0x90, 95, 127}, {0x90, 95, 0}});
    REQUIRE (waitFor ([&] { return rig.recording() && rig.position() > 0.5; }));
    rig.send (arturiaPort, controlNotes);
    rig.send (notesPort, pressed);
    // "All MIDI Ins" gets only the messages of hardware ports from Tracktion, not those of virtual ones.
    CHECK (waitFor ([&] { return rig.peakDb (keys) > -60.0; }));
    rig.send (notesPort, released);
    vibe::test::pumpMessageLoop (100);
    REQUIRE (rig.recording()); // notes 93-95 of the keyboard are no buttons
    rig.send (arturiaPort, {{0x90, 93, 127}, {0x90, 93, 0}});
    REQUIRE (waitFor ([&] { return !rig.recording(); }));

    auto pitches = rig.recordedPitches (keys);
    std::sort (pitches.begin(), pitches.end());
    CHECK (pitches == std::vector<int>{91, 92, 93, 94, 95});
    CHECK (rig.recordedPitches (all).empty());
}

TEST_CASE ("T-190 AC2 Tracktion never has a control port open, so All MIDI inputs cannot get it",
           "[midi][controllers][testdevices]")
{
    ControllerRig rig ({arturiaPort});
    // Tracktion passes messages on to "All MIDI Ins" from inside the device that has the port open. A controller is
    // disabled there from its first device-list update on: no playback context has an instance of it.
    rig.midiTrack ("all_midi_in");
    rig.settle();
    bool found = false;
    for (const auto& device : rig.host.engine().getDeviceManager().getMidiInDevices())
    {
        if (device->getName() != juce::String (arturiaPort))
            continue;
        found = true;
        CHECK_FALSE (device->isEnabled());
        auto* context = rig.dispatcher.context().project()->edit().getTransport().getCurrentPlaybackContext();
        REQUIRE (context != nullptr);
        for (auto* instance : context->getAllInputs())
            CHECK (&instance->owner != device.get());
    }
    CHECK (found);
}

TEST_CASE ("T-190 AC3 control ports are recognised by the Arturia name and as a second Windows port",
           "[midi][controllers]")
{
    CHECK (isControlPortName (arturiaPort));
    CHECK (isControlPortName ("KeyLab Essential 61 mk3 MCU/HUI"));
    CHECK (isControlPortName ("MIDIIN2 (KeyLab Essential 88 mk3)"));
    CHECK (isControlPortName (windowsPort));
    CHECK (isControlPortName ("MIDIIN3 (KL Essential 88 mk3 MIDI)"));
    CHECK (isControlPortName ("Arturia KeyLab mkII 88 DAW"));
    CHECK (isControlPortName ("Mackie Control"));
    CHECK (isControlPortName ("Mackie Control Universal Pro"));

    CHECK_FALSE (isControlPortName ("KeyLab Essential 88 mk3 MIDI"));
    CHECK_FALSE (isControlPortName ("Arturia KeyLab Essential 88"));
    // The second socket of an interface may have a keyboard on it; "daw" and "hui" as parts of names mean nothing.
    CHECK_FALSE (isControlPortName ("MIDIIN2 (UM-ONE)"));
    CHECK_FALSE (isControlPortName ("To DAW"));
    CHECK_FALSE (isControlPortName ("Mackie Onyx Producer")); // the brand of an audio interface
    CHECK_FALSE (isControlPortName ("Mackie"));
    CHECK_FALSE (isControlPortName ("Chuika Keys"));
    CHECK_FALSE (isControlPortName (vibe::audio::testMidiInputName));
    CHECK_FALSE (isControlPortName (""));
}

TEST_CASE ("T-190 AC3 midi.setInputController switches a port, the choice is kept after a restart",
           "[midi][controllers][testdevices]")
{
    const auto settings = std::make_shared<vibe::test::TempDir>();
    const std::string plain = "Some Keyboard Port 2";
    {
        ControllerRig rig ({arturiaPort, windowsPort, plain}, settings);
        for (const auto* port : {arturiaPort, windowsPort})
        {
            CHECK (rig.input (port).at ("controller") == true);
            CHECK (rig.input (port).at ("enabled") == false);
            CHECK_FALSE (rig.input (port).contains ("controllerError"));
        }
        CHECK (rig.input (plain).at ("controller") == false);
        CHECK (rig.input (plain).at ("enabled") == true);

        // Off: a normal input whose notes are played; its buttons are notes now.
        const auto off = call (rig.dispatcher, "midi.setInputController",
                               {{"id", ControllerRig::idOf (arturiaPort)}, {"controller", false}});
        CHECK (off.at ("controller") == false);
        CHECK (off.at ("enabled") == true);
        vibe::test::pumpMessageLoop (100);
        rig.send (arturiaPort, {{0x90, 94, 127}, {0x90, 94, 0}});
        vibe::test::pumpMessageLoop (200);
        CHECK_FALSE (rig.playing());

        // On: a port no rule recognises.
        const auto on = call (rig.dispatcher, "midi.setInputController",
                              {{"id", ControllerRig::idOf (plain)}, {"controller", true}});
        CHECK (on.at ("controller") == true);
        CHECK (on.at ("enabled") == false);
        vibe::test::pumpMessageLoop (100);
        rig.send (plain, {{0x90, 94, 127}, {0x90, 94, 0}});
        CHECK (waitFor ([&] { return rig.playing(); }));

        // Disabling a controller for notes leaves it one, enabling it makes it a normal input.
        const json windowsId = ControllerRig::idOf (windowsPort);
        CHECK (
            call (rig.dispatcher, "midi.setInputEnabled", {{"id", windowsId}, {"enabled", false}}).at ("controller") ==
            true);
        const auto enabled = call (rig.dispatcher, "midi.setInputEnabled", {{"id", windowsId}, {"enabled", true}});
        CHECK (enabled.at ("controller") == false);
        CHECK (enabled.at ("enabled") == true);

        const auto unknown = rig.dispatcher.dispatch ("midi.setInputController", {{"id", "x"}, {"controller", true}});
        REQUIRE_FALSE (unknown.ok());
        CHECK (unknown.error().code == vibe::commands::ErrorCode::invalidParams);
    }

    ControllerRig rig ({arturiaPort, windowsPort, plain}, settings);
    CHECK (rig.input (arturiaPort).at ("controller") == false);
    CHECK (rig.input (arturiaPort).at ("enabled") == true);
    CHECK (rig.input (windowsPort).at ("controller") == false);
    CHECK (rig.input (plain).at ("controller") == true);
    CHECK (rig.input (plain).at ("enabled") == false);
}

TEST_CASE ("T-190 a control port that cannot be opened is shown, and opens when it is switched on again",
           "[midi][controllers][testdevices]")
{
    ControllerRig rig ({"Some Keyboard Port 2"});
    const std::string port = "Some Keyboard Port 2";
    const json on{{"id", ControllerRig::idOf (port)}, {"controller", true}};
    rig.midi().setPortBusy (port, true);
    const auto busy = call (rig.dispatcher, "midi.setInputController", on);
    CHECK (busy.at ("controller") == true);
    CHECK (busy.at ("controllerError").get<std::string>().find ("could not be opened") != std::string::npos);
    rig.settle();
    CHECK (rig.input (port).contains ("controllerError"));

    rig.midi().setPortBusy (port, false);
    CHECK_FALSE (call (rig.dispatcher, "midi.setInputController", on).contains ("controllerError"));
    rig.send (port, {{0x90, 94, 127}});
    CHECK (waitFor ([&] { return rig.playing(); }));
}

TEST_CASE ("T-190 an unplugged controller that is still listed is not reported as used by another program",
           "[midi][controllers][testdevices]")
{
    ControllerRig rig ({arturiaPort});
    const json id = ControllerRig::idOf (arturiaPort);
    rig.midi().setPortPresent (arturiaPort, false, false);
    call (rig.dispatcher, "midi.setInputController", {{"id", id}, {"controller", false}});
    const auto unplugged =
        call (rig.dispatcher, "midi.setInputController", {{"id", id}, {"controller", true}}).at ("controllerError");
    CHECK (unplugged.get<std::string>().find ("not connected") != std::string::npos);
    CHECK (unplugged.get<std::string>().find ("nother program") == std::string::npos);

    rig.midi().setPortPresent (arturiaPort, true, false);
    CHECK_FALSE (call (rig.dispatcher, "midi.setInputController", {{"id", id}, {"controller", true}})
                     .contains ("controllerError"));
}

TEST_CASE ("T-190 AC4 handling a message does not allocate or wait for the message thread", "[midi][controllers]")
{
    const auto protocols = allProtocols();
    std::vector<juce::MidiMessage> messages;
    for (const auto& buttons : protocols)
        for (const auto* list : {&buttons.play, &buttons.stop, &buttons.record})
            for (const auto& bytes : *list)
                messages.emplace_back (bytes.data(), static_cast<int> (bytes.size()));

    vibe::audio::TransportButtonInput input (true);
    long allocations = -1;
    // More presses than the queue holds and nobody takes them (as while the message thread is busy): the MIDI thread
    // goes on, further presses are dropped.
    std::thread midiThread (
        [&]
        {
            const vibe::test::ScopedAllocationCount count;
            for (int i = 0; i < 1000; ++i)
                for (const auto& message : messages)
                    input.handleIncomingMidiMessage (nullptr, message);
            allocations = count.count();
        });
    midiThread.join();
    CHECK (allocations == 0);

    int taken = 0;
    while (input.take())
        ++taken;
    CHECK (taken > 0);
    CHECK (taken < vibe::audio::TransportButtonInput::queueCapacity + 1);
    CHECK_FALSE (input.take());
    input.handleIncomingMidiMessage (nullptr, juce::MidiMessage (0x90, 94, 127));
    CHECK (input.take()); // works again
}

TEST_CASE ("T-190 AC4 unplugging the keyboard while playing is safe, and it works again when plugged in",
           "[midi][controllers][testdevices]")
{
    ControllerRig rig ({arturiaPort});
    rig.send (arturiaPort, {{0x90, 94, 127}, {0x90, 94, 0}});
    REQUIRE (waitFor ([&] { return rig.playing(); }));

    // Messages keep arriving on the MIDI thread while the port goes away.
    std::atomic<bool> stop{false};
    std::thread sender (
        [&]
        {
            const std::vector<vibe::audio::TestMidiEvent> events (8, {0, {0x90, 91, 127}, 3});
            while (!stop)
            {
                (void)rig.midi().inject (events, true, arturiaPort);
                std::this_thread::sleep_for (std::chrono::milliseconds (1));
            }
        });
    for (int i = 0; i < 3; ++i)
    {
        rig.midi().setPortPresent (arturiaPort, false);
        CHECK (waitFor ([&] { return rig.input (arturiaPort).is_null(); }));
        vibe::test::pumpMessageLoop (50);
        CHECK (rig.playing());
        rig.midi().setPortPresent (arturiaPort, true);
        CHECK (waitFor ([&] { return !rig.input (arturiaPort).is_null(); }));
        vibe::test::pumpMessageLoop (50);
        CHECK (rig.playing());
    }
    stop = true;
    sender.join();

    const auto before = rig.position();
    CHECK (waitFor ([&] { return rig.position() > before; }));
    CHECK (rig.input (arturiaPort).at ("controller") == true);
    CHECK_FALSE (rig.input (arturiaPort).contains ("controllerError"));
    rig.send (arturiaPort, {{0x90, 93, 127}, {0x90, 93, 0}});
    CHECK (waitFor ([&] { return !rig.playing(); }));
}

TEST_CASE ("T-190 the play, stop and record state is sent to the button lights of MCU and HUI controllers",
           "[midi][controllers][testdevices]")
{
    using vibe::audio::ShortMidiMessage;
    ControllerRig rig ({arturiaPort});
    const auto sent = [&] (const std::vector<ShortMidiMessage>& expected)
    {
        return waitFor (
            [&]
            {
                auto lights = rig.midi().sentLights (arturiaPort);
                std::erase (lights, vibe::audio::huiPing);
                return lights.size() >= expected.size() &&
                       std::equal (expected.rbegin(), expected.rend(), lights.rbegin());
            });
    };

    SECTION ("nothing is sent before the port has shown its protocol")
    {
        call (rig.dispatcher, "transport.play");
        rig.send (arturiaPort, {{0xF0, 0x7F, 0x7F, 0x06, 0x02, 0xF7}}); // MMC has no lights
        vibe::test::pumpMessageLoop (200);
        CHECK (rig.midi().sentLights (arturiaPort).empty());
    }
    SECTION ("MCU")
    {
        rig.send (arturiaPort, {{0x90, 94, 127}, {0x90, 94, 0}});
        CHECK (sent ({{0x90, 94, 127}, {0x90, 93, 0}, {0x90, 95, 0}}));
        call (rig.dispatcher, "transport.stop"); // also when something else changes the state
        CHECK (sent ({{0x90, 94, 0}, {0x90, 93, 127}, {0x90, 95, 0}}));
        rig.midiTrack (ControllerRig::idOf (vibe::audio::testMidiInputName));
        rig.settle();
        call (rig.dispatcher, "transport.record");
        CHECK (sent ({{0x90, 94, 127}, {0x90, 93, 0}, {0x90, 95, 127}}));
    }
    SECTION ("HUI")
    {
        rig.send (arturiaPort, {{0xB0, 0x0F, 0x0E}, {0xB0, 0x2F, 0x44}, {0xB0, 0x0F, 0x0E}, {0xB0, 0x2F, 0x04}});
        CHECK (sent ({{0xB0, 0x0C, 0x0E}, {0xB0, 0x2C, 0x44}, {0xB0, 0x2C, 0x03}, {0xB0, 0x2C, 0x05}}));
        const auto pings = [&]
        {
            const auto lights = rig.midi().sentLights (arturiaPort);
            return std::count (lights.begin(), lights.end(), vibe::audio::huiPing);
        };
        CHECK (waitFor ([&] { return pings() >= 2; }));
    }
}

TEST_CASE ("T-190 the lights go to the output of the same port", "[midi][controllers]")
{
    using vibe::audio::matchingOutput;
    using Names = std::vector<std::string>;
    const std::string keys = "KeyLab Essential 88 mk3";

    CHECK (matchingOutput (arturiaPort, Names{keys + " MIDI", arturiaPort}, Names{keys + " MIDI", arturiaPort}) == 1);
    CHECK_FALSE (matchingOutput (arturiaPort, Names{arturiaPort}, Names{keys + " MIDI"}));

    // Windows cuts "MIDIOUT2 (" one character earlier than "MIDIIN2 (".
    const Names inputs{keys, windowsPort};
    CHECK (matchingOutput (windowsPort, inputs, Names{"Synth", keys, "MIDIOUT2 (KeyLab Essential 88 m"}) == 2);
    // More outputs than inputs (e.g. a MIDI THRU socket): the numbers do not match, so nothing is sent.
    CHECK_FALSE (matchingOutput (windowsPort, inputs,
                                 Names{keys, "MIDIOUT2 (KeyLab Essential 88 m", "MIDIOUT3 (KeyLab Essential 88 m"}));
}
