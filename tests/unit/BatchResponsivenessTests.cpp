// T-207: long commands and everybody else.
// AC2: transport.stop and transport.pause from a client and from a MIDI keyboard take effect within 100 ms while a
//      batch runs, also during a single step that cannot be interrupted; the audio has no gap.
// AC3: other clients' reading requests, and the meters, go on during a batch.
// AC4: a batch stays one undo step, all or nothing; edits of others neither get lost nor land inside it.
//
// The steps of the batches here take a fixed time (test.step sleeps), so that a slow machine makes them longer, not the
// tests wrong. What must happen within a wall-clock time is tried up to three times: a loaded CI machine may delay the
// threads once, but without the fix no attempt succeeds.

#include "support/AudioFixtures.h"
#include "support/TestEngine.h"
#include "vibe/EngineHost.h"
#include "vibe/audio/NullAudioDevice.h"
#include "vibe/audio/PlaybackBrake.h"
#include "vibe/audio/TestDevices.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/Project.h"
#include "vibe/rpc/RpcServer.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <ixwebsocket/IXNetSystem.h>
#include <ixwebsocket/IXWebSocket.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <functional>
#include <future>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

// Not part of Tracktion's public header: EditNodeBuilder::insertOptionalLastStageNode (called once per playback graph).
#include <tracktion_engine/playback/graph/tracktion_EditNodeBuilder.h>

using nlohmann::json;
using vibe::commands::CommandDispatcher;
using vibe::commands::CommandSpec;
using vibe::commands::ProjectRequirement;
using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;

namespace
{
constexpr double sampleRate = 48000.0;
constexpr double sineFrequency = 440.0;
constexpr const char* controllerPort = "KeyLab Essential 88 mk3 MCU/HUI";

/** Counts what the device plays, and keeps it on request. Audio thread: no allocation, locks or I/O. */
class Listener final : public vibe::audio::OutputTap
{
public:
    void outputBlock (std::int64_t, const float* const* channels, int numChannels, int numSamples) noexcept override
    {
        if (numChannels < 1)
            return;
        float peak = 0.0f;
        for (int i = 0; i < numSamples; ++i)
            peak = juce::jmax (peak, std::abs (channels[0][i]));
        if (peak > 0.01f)
            loud.fetch_add (numSamples);
        audible.store (peak > 0.01f);

        const int start = kept.load();
        const int todo = keeping.load() ? juce::jmin (numSamples, static_cast<int> (recorded.size()) - start) : 0;
        for (int i = 0; i < todo; ++i)
            recorded[static_cast<std::size_t> (start + i)] = channels[0][i];
        kept.store (start + juce::jmax (0, todo));
    }

    [[nodiscard]] double loudMilliseconds() const { return static_cast<double> (loud.load()) * 1000.0 / sampleRate; }

    std::atomic<std::int64_t> loud{0};
    std::atomic<bool> audible{false};
    std::atomic<bool> keeping{false};
    std::atomic<int> kept{0};
    std::vector<float> recorded = std::vector<float> (static_cast<std::size_t> (20 * sampleRate));
};

/** WebSocket client that notes when each message came. */
class Client final
{
public:
    struct Message
    {
        json content;
        Clock::time_point time;
        int step = 0; ///< steps of the running batch that had begun
    };

    Client (int port, const std::atomic<int>& stepCounter)
        : steps (stepCounter)
    {
        socket.setUrl ("ws://127.0.0.1:" + std::to_string (port) + "/");
        socket.disableAutomaticReconnection();
        socket.setOnMessageCallback (
            [this] (const ix::WebSocketMessagePtr& message)
            {
                if (message->type == ix::WebSocketMessageType::Open)
                    open = true;
                if (message->type != ix::WebSocketMessageType::Message)
                    return;
                Message next{json::parse (message->str), Clock::now(), steps.load()};
                std::function<void (const Message&)> callback;
                {
                    const std::lock_guard lock (mutex);
                    received.push_back (next);
                    callback = onMessage;
                }
                if (callback)
                    callback (next);
            });
        socket.start();
    }
    ~Client() { socket.stop(); }
    Client (const Client&) = delete;
    Client& operator= (const Client&) = delete;

    void send (int id, const std::string& method, const json& params = json::object())
    {
        socket.sendText (json{{"jsonrpc", "2.0"}, {"id", id}, {"method", method}, {"params", params}}.dump());
    }

    void setOnMessage (std::function<void (const Message&)> callback)
    {
        const std::lock_guard lock (mutex);
        onMessage = std::move (callback);
    }

    [[nodiscard]] std::vector<Message> messages() const
    {
        const std::lock_guard lock (mutex);
        return received;
    }

    [[nodiscard]] std::optional<Message> response (int id) const
    {
        for (const auto& message : messages())
            if (message.content.contains ("id") && message.content.at ("id") == id)
                return message;
        return std::nullopt;
    }

    /** The project.changed notifications with this cause. */
    [[nodiscard]] std::vector<Message> changes (const std::string& cause) const
    {
        std::vector<Message> result;
        for (const auto& message : messages())
            if (message.content.value ("method", "") == "project.changed" &&
                message.content.at ("params").at ("cause") == cause)
                result.push_back (message);
        return result;
    }

    std::atomic<bool> open{false};

private:
    const std::atomic<int>& steps;
    ix::WebSocket socket;
    mutable std::mutex mutex;
    std::vector<Message> received;
    std::function<void (const Message&)> onMessage;
};

json entry (const std::string& method, const json& params)
{
    return json{{"method", method}, {"params", params}};
}

json step (int duration)
{
    return entry ("test.step", {{"milliseconds", duration}});
}

/** The engine with the test devices in real time, an RPC server and two clients: the agent and the user. */
struct Rig
{
    Rig()
        : host (options (settings))
        , dispatcher (host.engine())
        , server (dispatcher, vibe::rpc::RpcServerOptions{0})
    {
        ix::initNetSystem();
        REQUIRE (host.audioDeviceError().empty());
        REQUIRE (dispatcher.registerCustomCommand (CommandSpec{"test.step", true, ProjectRequirement::required, true},
                                                   [this] (auto&, const json& params)
                                                   {
                                                       const int index = ++steps;
                                                       if (onStep)
                                                           onStep (index);
                                                       juce::Thread::sleep (params.at ("milliseconds").get<int>());
                                                       return json::object();
                                                   }));
        run ("project.new");
        REQUIRE_FALSE (server.start().has_value());
        agent.emplace (server.port(), steps);
        user.emplace (server.port(), steps);
        REQUIRE (pumpUntil ([&] { return agent->open && user->open && server.clientCount() == 2; }));
        // A device list that is rebuilt later would restart playback.
        REQUIRE (pumpUntil (
            [&]
            {
                return host.engine().getDeviceManager().findMidiInputDeviceForID (
                           vibe::audio::testMidiInputDeviceId (controllerPort)) != nullptr;
            }));
        vibe::test::pumpMessageLoop (100);
        host.engine().getDeviceManager().dispatchPendingUpdates();

        auto* const output =
            vibe::audio::asNullRealtimeDevice (host.engine().getDeviceManager().deviceManager.getCurrentAudioDevice());
        REQUIRE (output != nullptr);
        output->setOutputTap (&listener);
    }

    ~Rig()
    {
        if (auto* const output = vibe::audio::asNullRealtimeDevice (
                host.engine().getDeviceManager().deviceManager.getCurrentAudioDevice()))
            output->setOutputTap (nullptr);
        agent.reset();
        user.reset();
        server.stop();
    }

    static vibe::EngineHostOptions options (const vibe::test::TempDir& folder)
    {
        vibe::EngineHostOptions result;
        result.applicationName = "VibeDAWTests";
        result.settingsDirectory = folder.path();
        result.audioDevice = vibe::AudioDeviceMode::test;
        result.sampleRate = sampleRate;
        result.testMidiPorts = {controllerPort};
        return result;
    }

    static bool pumpUntil (const std::function<bool()>& done, std::chrono::seconds timeout = std::chrono::seconds (60))
    {
        const auto deadline = Clock::now() + timeout;
        while (!done())
        {
            if (Clock::now() > deadline)
                return false;
            vibe::test::pumpMessageLoop (2);
        }
        return true;
    }

    json run (const std::string& method, const json& params = json::object())
    {
        const auto result = dispatcher.dispatch (method, params);
        INFO (method << " " << params.dump() << " -> " << result.toJson().dump().substr (0, 1000));
        REQUIRE (result.ok());
        return result.value();
    }

    std::string track (const std::string& kind)
    {
        return run ("track.create", {{"kind", kind}}).at ("track").at ("id").get<std::string>();
    }

    std::string midiClip (const std::string& onTrack, double start = 0.0)
    {
        return run ("clip.createMidi", {{"trackId", onTrack}, {"start", start}, {"length", 4.0}})
            .at ("clip")
            .at ("id")
            .get<std::string>();
    }

    /** An audio track that plays a sine for 30 s. */
    void addSine()
    {
        const auto file = files.file ("sine.wav");
        REQUIRE (vibe::test::writeSineWav (file, 30.0, sineFrequency));
        run ("clip.importAudio",
             {{"trackId", track ("audio")}, {"filePath", file.getFullPathName().toStdString()}, {"start", 0.0}});
    }

    void play()
    {
        run ("transport.play");
        REQUIRE (pumpUntil ([&] { return listener.audible.load(); }));
        vibe::test::pumpMessageLoop (300);
    }

    bool playing() { return run ("transport.get").at ("playing").get<bool>(); }
    int undoSteps() { return dispatcher.context().project()->undoManager().getUndoDescriptions().size(); }
    double position() { return run ("transport.get").at ("position").get<double>(); }

    void sendBatch (const json& commands, int id = 1, const std::string& label = "Agent's batch")
    {
        steps = 0;
        agent->send (id, "edit.batch", {{"label", label}, {"commands", commands}});
    }

    json batchResponse (int id = 1)
    {
        REQUIRE (pumpUntil ([&] { return agent->response (id).has_value(); }));
        return agent->response (id)->content;
    }

    /** What the keyboard's button sends (MCU). Any thread. */
    void press (std::uint8_t note)
    {
        std::vector<vibe::audio::TestMidiEvent> events (1);
        events[0].bytes[0] = 0x90;
        events[0].bytes[1] = note;
        events[0].bytes[2] = 0x7F;
        events[0].size = 3;
        (void)host.testDevices()->midiInput().inject (events, true, controllerPort);
    }

    juce::ScopedJuceInitialiser_GUI juceInit;
    vibe::test::TempDir settings;
    vibe::test::TempDir files;
    Listener listener;
    vibe::EngineHost host;
    CommandDispatcher dispatcher;
    vibe::rpc::RpcServer server;
    std::atomic<int> steps{0};
    std::function<void (int)> onStep;
    std::optional<Client> agent;
    std::optional<Client> user;
};

/** Steps and real edits on another track, so that playback has something to take over at the end. */
json longBatch (const std::string& clip, int count, int stepMilliseconds)
{
    auto commands = json::array();
    for (int i = 0; i < count; ++i)
    {
        commands.push_back (step (stepMilliseconds));
        commands.push_back (entry (
            "notes.add",
            {{"clipId", clip},
             {"notes",
              json::array ({json{{"pitch", 30 + i % 60}, {"start", 0.0}, {"length", 1.0}, {"velocity", 90}}})}}));
    }
    return commands;
}

/** How a stop comes in, and what it does. */
struct StopSource
{
    const char* name;
    std::function<void (Rig&)> send;
    bool pauses;
};

const std::array<StopSource, 4> stopSources{{
    {"transport.stop of a client", [] (Rig& rig) { rig.user->send (99, "transport.stop"); }, false},
    {"transport.pause of a client", [] (Rig& rig) { rig.user->send (99, "transport.pause"); }, true},
    {"stop button of a keyboard", [] (Rig& rig) { rig.press (93); }, false},
    {"play/pause button of a keyboard", [] (Rig& rig) { rig.press (94); }, true},
}};

/** Plays, sends `commands` and, when step `atStep` begins, the stop. Returns how long the sine was still heard after
    that, in milliseconds of audio, measured before the batch ended. */
double soundAfterStop (Rig& rig, const StopSource& source, const json& commands, int atStep)
{
    rig.play();
    std::optional<double> before;
    rig.onStep = [&] (int index)
    {
        if (index != atStep)
            return;
        before = rig.listener.loudMilliseconds();
        source.send (rig);
    };
    static int nextId = 100;
    const int id = ++nextId;
    rig.sendBatch (commands, id);
    std::optional<double> after;
    // The last step of each batch here is short and notes what was heard until then.
    const auto stopNoting = rig.onStep;
    const auto lastStep = std::count_if (commands.begin(), commands.end(),
                                         [] (const json& command) { return command.at ("method") == "test.step"; });
    rig.onStep = [&, stopNoting] (int index)
    {
        stopNoting (index);
        if (index == lastStep)
            after = rig.listener.loudMilliseconds();
    };
    const auto response = rig.batchResponse (id);
    rig.onStep = {};
    INFO (response.dump().substr (0, 500));
    REQUIRE (response.contains ("result"));
    REQUIRE (before.has_value());
    REQUIRE (after.has_value());
    return *after - *before;
}

/** The largest jump of the recorded sine against its own continuation; 0 for a sine without a gap. */
double worstBreak (const Listener& listener)
{
    const double factor = 2.0 * std::cos (2.0 * juce::MathConstants<double>::pi * sineFrequency / sampleRate);
    double worst = 0.0;
    const auto& x = listener.recorded;
    for (std::size_t i = 2; i < static_cast<std::size_t> (listener.kept.load()); ++i)
        worst = juce::jmax (worst, std::abs (static_cast<double> (x[i]) - factor * static_cast<double> (x[i - 1]) +
                                             static_cast<double> (x[i - 2])));
    return worst;
}
} // namespace

TEST_CASE ("T-207 AC2 stop and pause take effect within 100 ms during a long batch",
           "[commands][batch][rpc][transport][testdevices]")
{
    const auto& source = stopSources[GENERATE (std::size_t{0}, std::size_t{1}, std::size_t{2}, std::size_t{3})];
    INFO (source.name);
    Rig rig;
    rig.addSine();
    const auto clip = rig.midiClip (rig.track ("midi"));

    double heard = 0.0;
    for (int attempt = 0; attempt < 3; ++attempt)
    {
        rig.run ("transport.setPosition", {{"position", 1.0}});
        heard = soundAfterStop (rig, source, longBatch (clip, 40, 25), 5);
        CHECK_FALSE (rig.playing());
        CHECK (rig.run ("notes.list", {{"clipId", clip}}).at ("notes").size() == 40U);
        // As without a batch: stop goes back to where playback began, pause stays.
        if (source.pauses)
            CHECK (rig.position() > 1.1);
        else
            CHECK (std::abs (rig.position() - 1.0) < 1.0e-6);
        rig.run ("edit.undo");
        if (heard <= 100.0)
            break;
    }
    CHECK (heard <= 100.0);
}

TEST_CASE ("T-207 AC2 stop and pause silence playback within 100 ms during one step that takes long",
           "[commands][batch][rpc][transport][testdevices]")
{
    const auto& source = stopSources[GENERATE (std::size_t{0}, std::size_t{1}, std::size_t{2}, std::size_t{3})];
    INFO (source.name);
    Rig rig;
    rig.addSine();

    double heard = 0.0;
    for (int attempt = 0; attempt < 3; ++attempt)
    {
        rig.run ("transport.setPosition", {{"position", 1.0}});
        heard = soundAfterStop (rig, source, json::array ({step (1000), step (1)}), 1);
        // The command itself follows, and playback does not start again (AC2: nor does a play/pause button start it).
        REQUIRE (rig.pumpUntil ([&] { return !rig.playing(); }));
        vibe::test::pumpMessageLoop (300);
        CHECK_FALSE (rig.playing());
        CHECK_FALSE (rig.listener.audible);
        if (source.pauses)
            CHECK ((rig.position() > 1.1 && rig.position() < 2.9)); // where the sound ended, not where the step did
        else
            CHECK (std::abs (rig.position() - 1.0) < 1.0e-6);
        if (heard <= 100.0)
            break;
    }
    CHECK (heard <= 100.0);

    // The brake is off again: playback can start and go on.
    rig.play();
    CHECK (rig.playing());
    rig.run ("transport.stop");
}

TEST_CASE ("T-207 AC2 playback goes on without a gap while a batch runs and ends",
           "[commands][batch][rpc][transport][testdevices]")
{
    Rig rig;
    rig.addSine();
    const auto midi = rig.track ("midi");
    const auto clip = rig.midiClip (midi);
    const auto audio = rig.track ("audio");
    const auto other = rig.files.file ("other.wav");
    juce::AudioBuffer<float> silence (2, 480000);
    silence.clear();
    juce::WavAudioFormat wav;
    REQUIRE (vibe::test::writeAudioFile (wav, other, silence, sampleRate));
    rig.play();
    rig.listener.keeping = true;

    auto commands = longBatch (clip, 20, 20);
    commands.push_back (entry (
        "clip.importAudio", {{"trackId", audio}, {"filePath", other.getFullPathName().toStdString()}, {"start", 0.0}}));
    commands.push_back (entry ("track.delete", {{"trackId", midi}}));
    commands.push_back (entry ("track.create", {{"kind", "midi"}}));
    commands.push_back (step (20));
    rig.sendBatch (commands);
    const auto response = rig.batchResponse();
    REQUIRE (response.contains ("result"));
    vibe::test::pumpMessageLoop (300);
    rig.listener.keeping = false;
    vibe::test::pumpMessageLoop (20);

    CHECK (rig.playing());
    CHECK (rig.listener.kept.load() > static_cast<int> (0.5 * sampleRate));
    CHECK (worstBreak (rig.listener) < 0.001); // 16-bit steps; a missing block would be a jump of about 0.03 or more
}

TEST_CASE ("T-207 AC2 a stop sent after a waiting play still wins", "[commands][batch][rpc][transport][testdevices]")
{
    Rig rig;
    rig.addSine();
    rig.play();
    rig.onStep = [&] (int index)
    {
        if (index != 3)
            return;
        rig.user->send (10, "transport.play");
        rig.user->send (11, "transport.stop");
    };
    auto commands = json::array();
    for (int i = 0; i < 20; ++i)
        commands.push_back (step (25));
    rig.sendBatch (commands);
    CHECK (rig.batchResponse().contains ("result"));
    REQUIRE (rig.pumpUntil ([&] { return rig.user->response (10) && rig.user->response (11); }));
    vibe::test::pumpMessageLoop (100);
    CHECK (rig.user->response (11)->time < rig.user->response (10)->time);
    CHECK (rig.user->response (11)->step < 20);
    CHECK_FALSE (rig.playing());
    const auto messages = rig.user->messages();
    CHECK (std::count_if (messages.begin(), messages.end(),
                          [] (const auto& message) { return message.content.value ("id", 0) == 11; }) == 1);
}

TEST_CASE ("T-207 AC2 a stop sent after a waiting record still wins", "[commands][batch][rpc][transport][testdevices]")
{
    const bool keyboard = GENERATE (false, true);
    INFO ((keyboard ? "buttons of a keyboard" : "commands of a client"));
    Rig rig;
    rig.addSine();
    const auto recorded = rig.track ("audio");
    rig.run ("track.setInput", {{"trackId", recorded}, {"audioChannels", json::array ({"Test In 1"})}});
    rig.run ("track.setMonitor", {{"trackId", recorded}, {"monitor", "off"}});
    rig.run ("track.setArmed", {{"trackId", recorded}, {"armed", true}});
    rig.play();
    rig.onStep = [&] (int index)
    {
        if (index == 3)
        {
            if (keyboard)
                rig.press (95);
            else
                rig.user->send (10, "transport.record");
        }
        if (index == 5)
        {
            if (keyboard)
                rig.press (93);
            else
                rig.user->send (11, "transport.stop");
        }
    };
    auto commands = json::array();
    for (int i = 0; i < 20; ++i)
        commands.push_back (step (25));
    rig.sendBatch (commands);
    CHECK (rig.batchResponse().contains ("result"));
    // The recording began (after the batch) and was ended again.
    REQUIRE (rig.pumpUntil ([&] { return !rig.user->changes ("transport.record").empty(); }));
    vibe::test::pumpMessageLoop (500);
    CHECK_FALSE (rig.dispatcher.context().project()->recorder().isActive());
    CHECK_FALSE (rig.playing());
    CHECK_FALSE (rig.listener.audible);
    if (!keyboard)
    {
        CHECK (rig.user->response (10)->content.contains ("result"));
        CHECK (rig.user->response (11)->step < 20);
    }
}

TEST_CASE ("T-207 AC2 the brake waits for a slow stop, not for a quick one, and never ends a recording",
           "[transport][brake]")
{
    const auto brake = std::make_shared<vibe::audio::PlaybackBrake>();
    const auto wait = []
    { juce::Thread::sleep (static_cast<int> (vibe::audio::PlaybackBrake::delayMilliseconds) + 10); };
    CHECK_FALSE (brake->shouldStop (true));
    CHECK (brake->isPlaying());
    {
        const vibe::audio::PlaybackBrake::Token served (brake);
    }
    wait();
    CHECK_FALSE (brake->shouldStop (true));

    {
        const vibe::audio::PlaybackBrake::Token waiting (brake);
        wait();
        CHECK (brake->isEngaged());
        CHECK (brake->shouldStop (true));
        CHECK_FALSE (brake->shouldStop (false));
        CHECK_FALSE (brake->isPlaying());
        // A play command that ran after the stop came in, and a stop after that.
        brake->playbackRequested();
        CHECK_FALSE (brake->shouldStop (true));
        const vibe::audio::PlaybackBrake::Token later (brake);
        CHECK_FALSE (brake->shouldStop (true));
        wait();
        CHECK (brake->shouldStop (true));
        brake->setRecording (true);
        CHECK_FALSE (brake->shouldStop (true));
        brake->setRecording (false);
        CHECK (brake->shouldStop (true));
    }
    CHECK_FALSE (brake->isEngaged());
}

TEST_CASE ("T-207 AC2 the play button of a keyboard starts a project that replaced a playing one",
           "[rpc][transport][testdevices]")
{
    Rig rig;
    rig.addSine();
    rig.play();
    rig.run ("project.new");
    CHECK_FALSE (rig.playing());
    rig.press (94);
    CHECK (rig.pumpUntil ([&] { return rig.playing(); }, std::chrono::seconds (10)));
    rig.press (94);
    CHECK (rig.pumpUntil ([&] { return !rig.playing(); }, std::chrono::seconds (10)));
}

TEST_CASE ("T-207 AC3 other clients read and see meters during a batch", "[commands][batch][rpc][testdevices]")
{
    Rig rig;
    rig.addSine();
    const auto clip = rig.midiClip (rig.track ("midi"));
    rig.play();
    const auto before = rig.run ("project.get");
    const auto history = rig.run ("edit.getHistory");

    // The user asks again as soon as it has its answer, all the time.
    std::atomic<int> nextId{1000};
    const std::array<std::pair<std::string, json>, 4> questions{{{"transport.get", json::object()},
                                                                 {"project.get", json::object()},
                                                                 {"notes.list", {{"clipId", clip}}},
                                                                 {"edit.getHistory", json::object()}}};
    std::atomic<bool> asking{false};
    const auto ask = [&]
    {
        const int id = ++nextId;
        const auto& [method, params] = questions[static_cast<std::size_t> (id) % questions.size()];
        rig.user->send (id, method, params);
    };
    rig.user->setOnMessage (
        [&] (const Client::Message& message)
        {
            if (asking && message.content.contains ("id"))
                ask();
        });
    constexpr int count = 40;
    rig.onStep = [&] (int index)
    {
        if (index == 1)
        {
            asking = true;
            ask();
        }
        if (index == count)
            asking = false;
    };
    rig.sendBatch (longBatch (clip, count, 25));
    REQUIRE (rig.batchResponse().contains ("result"));
    rig.user->setOnMessage ({});

    // Between two answers at most four steps of 25 ms, however slow the machine makes them.
    int lastStep = 1;
    int widest = 0;
    int answers = 0;
    std::size_t mostNotes = 0;
    int meters = 0;
    for (const auto& message : rig.user->messages())
    {
        if (message.step < 1 || message.step >= count)
            continue;
        if (message.content.value ("method", "") == "mixer.meters")
            ++meters;
        if (!message.content.contains ("id"))
            continue;
        INFO (message.content.dump().substr (0, 500));
        REQUIRE (message.content.contains ("result"));
        const auto& result = message.content.at ("result");
        widest = juce::jmax (widest, message.step - lastStep);
        lastStep = message.step;
        ++answers;
        switch (message.content.at ("id").get<int>() % 4)
        {
        case 0:
            CHECK (result.at ("playing") == true);
            break;
        case 1:
            CHECK (result == before); // never a half-done batch
            break;
        case 2:
            mostNotes = juce::jmax (mostNotes, result.at ("notes").size());
            break;
        default:
            CHECK (result == history);
        }
    }
    CHECK (widest <= 4);
    CHECK (count - lastStep <= 4);
    CHECK (answers >= count / 4);
    CHECK (mostNotes > 0); // details show what the batch has done so far
    CHECK (meters >= count / 8);
    // One change for everybody, with everything in it.
    REQUIRE (rig.pumpUntil ([&] { return rig.user->changes ("edit.batch").size() == 1; }));
    CHECK (rig.user->changes ("edit.batch")[0].content["params"]["project"] == rig.run ("project.get"));
}

TEST_CASE ("T-207 AC3 others are served between the parts of the end of a batch in a large project",
           "[commands][batch][rpc][testdevices]")
{
    // The graph, the project snapshot and its text each take a time that grows with the project; no request may have to
    // wait for more than one of them. The order of events shows it, however fast the machine is. A request is given
    // 200 ms to reach the server; the one that has to come in during the snapshot is sent after a third of the time
    // that a snapshot takes on this machine. Three attempts, as above.
    Rig rig;
    auto create = json::array();
    for (int i = 0; i < 100; ++i)
        create.push_back (entry ("track.create", {{"kind", "midi"}}));
    auto fill = json::array();
    const auto tracks = rig.run ("edit.batch", {{"commands", create}});
    for (const auto& created : tracks.at ("results"))
    {
        const auto& track = created.at ("track").at ("id");
        fill.push_back (entry ("device.addEffect", {{"trackId", track}, {"pluginId", "eq"}}));
        fill.push_back (entry ("clip.createMidi", {{"trackId", track}, {"start", 0.0}, {"length", 64.0}}));
    }
    // The notes make the snapshot long (notesHash).
    auto notes = json::array();
    for (int i = 0; i < 256; ++i)
        notes.push_back ({{"pitch", 30 + i % 60}, {"start", i * 0.25}, {"length", 0.25}, {"velocity", 90}});
    auto play = json::array();
    const auto filled = rig.run ("edit.batch", {{"commands", fill}});
    for (const auto& created : filled.at ("results"))
        if (created.contains ("clip"))
            play.push_back (entry ("notes.add", {{"clipId", created.at ("clip").at ("id")}, {"notes", notes}}));
    REQUIRE (play.size() == 100);
    rig.run ("edit.batch", {{"commands", play}});
    rig.dispatcher.enableAutosave (rig.settings.file ("state"), rig.settings.file ("recovery"));
    rig.run ("transport.play");
    vibe::test::pumpMessageLoop (300);

    auto& lastStage = tracktion::EditNodeBuilder::insertOptionalLastStageNode;
    const auto original = lastStage;
    const juce::ScopeGuard restore{[&] { lastStage = original; }};

    const auto snapshotStart = Clock::now();
    rig.run ("project.get");
    const auto snapshotTime = Clock::now() - snapshotStart;

    constexpr int count = 3;
    constexpr int travelTime = 200;
    constexpr milliseconds loopTime{3};
    bool beforeGraph = false;
    bool beforeSnapshot = false;
    bool beforeText = false;
    for (int attempt = 0; attempt < 3 && !(beforeGraph && beforeSnapshot && beforeText); ++attempt)
    {
        const int id = 10 * (attempt + 1);
        const auto changesBefore = rig.user->changes ("edit.batch").size();
        bool graphBuilt = false;
        std::optional<vibe::recovery::AutosaveOutcome> autosave;
        std::future<void> askLater;
        lastStage = [&] (std::unique_ptr<tracktion::graph::Node> node)
        {
            if (rig.steps == count && !std::exchange (graphBuilt, true))
            {
                const auto deadline = Clock::now() + std::chrono::seconds (2);
                while (!rig.user->response (id) && Clock::now() < deadline)
                    juce::Thread::sleep (2);
                beforeGraph = rig.user->response (id).has_value();
                rig.user->send (id + 1, "transport.get");
                // Runs in the message loop between the graph and the snapshot, after requests were served there.
                juce::MessageManager::callAsync (
                    [&]
                    {
                        autosave = rig.dispatcher.runAutosave (Clock::now() + std::chrono::hours (1));
                        askLater = std::async (std::launch::async,
                                               [&]
                                               {
                                                   std::this_thread::sleep_for (loopTime + snapshotTime / 3);
                                                   rig.user->send (id + 2, "project.get");
                                               });
                        std::this_thread::sleep_for (loopTime); // longer than the message loop runs there
                    });
                juce::Thread::sleep (travelTime);
            }
            return original (std::move (node));
        };
        rig.onStep = [&] (int index)
        {
            if (index != count)
                return;
            // As if others had been served a moment ago: the end of a batch does not wait for the next interval.
            rig.user->send (id, "transport.get");
            juce::Thread::sleep (travelTime);
            rig.dispatcher.context().restartInterludes();
        };
        rig.sendBatch (json::array ({step (1), step (1), step (0)}), id);
        CHECK (rig.batchResponse (id).contains ("result"));
        REQUIRE (rig.pumpUntil (
            [&]
            {
                return rig.user->changes ("edit.batch").size() == changesBefore + 1 &&
                       rig.user->response (id + 1).has_value() && rig.user->response (id + 2).has_value();
            }));
        lastStage = original;
        rig.onStep = {};
        REQUIRE (graphBuilt);

        // The server sends to one client in order.
        const auto changed = rig.user->changes ("edit.batch").back();
        beforeSnapshot = rig.user->response (id + 1)->time < changed.time;
        beforeText = rig.user->response (id + 2)->time < changed.time;
        // Who asks after the batch reads its result, although project.changed is still to come.
        CHECK (rig.user->response (id + 2)->content.at ("result") == changed.content.at ("params").at ("project"));
        // Not another long part in between: a copy that is due waits for the timer's next tick.
        CHECK (autosave == vibe::recovery::AutosaveOutcome::idle);
    }
    CHECK (beforeGraph);
    CHECK (beforeSnapshot);
    CHECK (beforeText);
    CHECK (rig.dispatcher.runAutosave (Clock::now() + std::chrono::hours (1)) ==
           vibe::recovery::AutosaveOutcome::written);
    rig.run ("transport.stop");
}

TEST_CASE ("T-207 AC3 a client's reads stay behind its own waiting edits", "[commands][batch][rpc][testdevices]")
{
    Rig rig;
    const auto midi = rig.track ("midi");
    rig.onStep = [&] (int index)
    {
        if (index != 2)
            return;
        rig.user->send (10, "track.rename", {{"trackId", midi}, {"name", "Mine"}});
        rig.user->send (11, "project.get");
        rig.user->send (12, "transport.get");
    };
    auto commands = json::array();
    for (int i = 0; i < 20; ++i)
        commands.push_back (step (20));
    rig.sendBatch (commands);
    CHECK (rig.batchResponse().contains ("result"));
    REQUIRE (rig.pumpUntil ([&] { return rig.user->response (11).has_value(); }));
    CHECK (rig.user->response (12)->step < 20);
    CHECK (rig.user->response (10)->step == 20);
    CHECK (rig.user->response (11)->step == 20);
    CHECK (rig.user->response (11)->content.at ("result").dump().find ("Mine") != std::string::npos);
}

TEST_CASE ("T-207 AC4 a batch is one undo step and an edit of another client is the next one",
           "[commands][batch][rpc][undo][testdevices]")
{
    Rig rig;
    rig.addSine();
    const auto midi = rig.track ("midi");
    const auto clip = rig.midiClip (midi);
    rig.play();
    const auto before = rig.run ("project.get");
    const auto undoBefore = rig.undoSteps();

    rig.onStep = [&] (int index)
    {
        if (index == 5)
            rig.user->send (10, "track.rename", {{"trackId", midi}, {"name", "Mine"}});
    };
    // Longer than the 350 ms after which Tracktion's timer starts a new undo step by itself.
    rig.sendBatch (longBatch (clip, 40, 25));
    CHECK (rig.batchResponse().contains ("result"));
    REQUIRE (rig.pumpUntil ([&] { return rig.user->response (10).has_value(); }));
    CHECK (rig.user->response (10)->content.contains ("result"));
    CHECK (rig.user->response (10)->step == 40); // not in the middle

    CHECK (rig.undoSteps() == undoBefore + 2);
    CHECK (rig.run ("notes.list", {{"clipId", clip}}).at ("notes").size() == 40U);

    rig.run ("edit.undo"); // the user's
    CHECK (rig.run ("notes.list", {{"clipId", clip}}).at ("notes").size() == 40U);
    rig.run ("edit.undo"); // the whole batch
    auto undone = rig.run ("project.get");
    CHECK (undone.at ("tracks") == before.at ("tracks"));
    CHECK (rig.run ("notes.list", {{"clipId", clip}}).at ("notes").empty());
    rig.run ("edit.redo");
    CHECK (rig.run ("notes.list", {{"clipId", clip}}).at ("notes").size() == 40U);
}

TEST_CASE ("T-207 AC4 a batch that fails after others were served leaves nothing behind",
           "[commands][batch][rpc][undo][testdevices]")
{
    Rig rig;
    rig.addSine();
    const auto clip = rig.midiClip (rig.track ("midi"));
    rig.play();
    const auto before = rig.run ("project.get");
    const auto undoBefore = rig.undoSteps();

    rig.onStep = [&] (int index)
    {
        if (index == 20)
            rig.user->send (10, "notes.list", {{"clipId", clip}});
        if (index == 25)
            rig.user->send (11, "track.create", {{"kind", "audio"}});
    };
    auto commands = longBatch (clip, 30, 20);
    commands.push_back (entry ("clip.delete", {{"clipId", "no such clip"}}));
    rig.sendBatch (commands);
    const auto response = rig.batchResponse();
    REQUIRE (response.contains ("error"));
    CHECK (response.at ("error").at ("data").at ("index") == 60);

    // The user saw notes of the batch, so it is told that they are gone.
    REQUIRE (rig.pumpUntil ([&] { return rig.user->response (11).has_value(); }));
    CHECK (rig.user->response (10)->step < 30);
    CHECK_FALSE (rig.user->response (10)->content.at ("result").at ("notes").empty());
    REQUIRE (rig.user->changes ("edit.batch").size() == 1);
    CHECK (rig.user->changes ("edit.batch")[0].content["params"]["project"] == before);

    // The user's own edit is there, alone in its step.
    CHECK (rig.user->response (11)->content.contains ("result"));
    CHECK (rig.undoSteps() == undoBefore + 1);
    CHECK (rig.playing());
    rig.run ("edit.undo");
    CHECK (rig.run ("project.get") == before);
}

TEST_CASE ("T-207 AC4 the user's open gesture goes on after a batch", "[commands][batch][rpc][gestures][testdevices]")
{
    Rig rig;
    const auto midi = rig.track ("midi");
    const auto clip = rig.midiClip (midi);
    const auto volume = [&] (int id, double db, const char* phase)
    {
        rig.user->send (id, "mixer.setVolume",
                        {{"trackId", midi}, {"volumeDb", db}, {"gesture", {{"id", "drag"}, {"phase", phase}}}});
    };
    volume (10, -3.0, "update");
    REQUIRE (rig.pumpUntil ([&] { return rig.user->response (10).has_value(); }));
    INFO (rig.user->response (10)->content.dump());
    REQUIRE (rig.user->response (10)->content.contains ("result"));

    rig.onStep = [&] (int index)
    {
        if (index == 5)
            volume (11, -6.0, "update");
        if (index == 10)
            volume (12, -9.0, "end");
    };
    rig.sendBatch (longBatch (clip, 20, 25));
    REQUIRE (rig.batchResponse().contains ("result"));
    REQUIRE (rig.pumpUntil ([&] { return rig.user->response (12).has_value(); }));
    CHECK (rig.user->response (11)->content.contains ("result"));
    CHECK (rig.user->response (12)->content.contains ("result"));

    const auto volumeNow = [&]
    {
        const auto project = rig.run ("project.get");
        for (const auto& track : project.at ("tracks"))
            if (track.at ("id") == midi)
                return track.at ("volumeDb").get<double>();
        return 1000.0;
    };
    CHECK (std::abs (volumeNow() + 9.0) < 0.01);
    // The rest of the gesture, the batch, the part of the gesture before it (ADR-087: another step splits it).
    rig.run ("edit.undo");
    CHECK (std::abs (volumeNow() + 3.0) < 0.01);
    CHECK (rig.run ("notes.list", {{"clipId", clip}}).at ("notes").size() == 20U);
    rig.run ("edit.undo");
    CHECK (rig.run ("notes.list", {{"clipId", clip}}).at ("notes").empty());
    CHECK (std::abs (volumeNow() + 3.0) < 0.01);
    rig.run ("edit.undo");
    CHECK (std::abs (volumeNow()) < 0.01);
}

TEST_CASE ("T-207 AC4 stopping a recording waits for the end of the batch", "[commands][batch][rpc][testdevices]")
{
    Rig rig;
    const auto clip = rig.midiClip (rig.track ("midi"));
    const auto recorded = rig.track ("audio");
    rig.run ("track.setInput", {{"trackId", recorded}, {"audioChannels", json::array ({"Test In 1"})}});
    rig.run ("track.setMonitor", {{"trackId", recorded}, {"monitor", "off"}});
    rig.run ("track.setArmed", {{"trackId", recorded}, {"armed", true}});
    rig.run ("transport.record");
    REQUIRE (rig.pumpUntil ([&] { return rig.position() > 0.5; }));
    const auto undoBefore = rig.undoSteps();

    rig.onStep = [&] (int index)
    {
        if (index == 5)
            rig.user->send (10, "transport.stop");
    };
    auto commands = longBatch (clip, 20, 25);
    commands.push_back (step (300)); // the brake must not end the take in the middle of the batch
    rig.sendBatch (commands);
    CHECK (rig.batchResponse().contains ("result"));
    REQUIRE (rig.pumpUntil ([&] { return rig.user->response (10).has_value(); }));
    CHECK (rig.user->response (10)->step == 21);
    CHECK (rig.user->response (10)->content.contains ("result"));
    CHECK_FALSE (rig.playing());
    // The take is its own step, on top of the batch.
    CHECK (rig.undoSteps() == undoBefore + 2);
    rig.run ("edit.undo");
    CHECK (rig.run ("notes.list", {{"clipId", clip}}).at ("notes").size() == 20U);
}

TEST_CASE ("T-207 AC1 a batch builds the playback graph once, however many commands it has",
           "[commands][batch][transport]")
{
    vibe::test::TestEngine engine (vibe::AudioDeviceMode::nullRealtime);
    CommandDispatcher dispatcher (engine.engine());
    const auto run = [&] (const std::string& method, const json& params = json::object())
    {
        const auto result = dispatcher.dispatch (method, params);
        INFO (method << " -> " << result.toJson().dump().substr (0, 1000));
        REQUIRE (result.ok());
        return result.value();
    };
    engine.engine().getDeviceManager().dispatchPendingUpdates();
    run ("project.new");
    const auto track = run ("track.create", {{"kind", "midi"}}).at ("track").at ("id").get<std::string>();
    run ("transport.play");
    vibe::test::pumpMessageLoop (300);

    auto& lastStage = tracktion::EditNodeBuilder::insertOptionalLastStageNode;
    const auto original = lastStage;
    const juce::ScopeGuard restore{[&] { lastStage = original; }};
    int graphs = 0;
    lastStage = [&] (std::unique_ptr<tracktion::graph::Node> node)
    {
        ++graphs;
        return original (std::move (node));
    };

    auto commands = json::array();
    for (int i = 0; i < 40; ++i)
        commands.push_back (
            entry ("clip.createMidi", {{"trackId", track}, {"start", 4.0 * i + 100.0}, {"length", 4.0}}));
    run ("edit.batch", {{"commands", commands}});
    CHECK (graphs >= 1);
    CHECK (graphs <= 2);
    run ("transport.stop");
}

TEST_CASE ("T-207 AC3 others are served while a command works on files", "[commands][rpc][testdevices]")
{
    Rig rig;
    bool passedOn = false;
    std::atomic<bool> otherThread{false};
    REQUIRE (rig.dispatcher.registerCustomCommand (
        CommandSpec{"test.files", true, ProjectRequirement::required, true},
        [&] (vibe::commands::CommandContext& context, const json&)
        {
            try
            {
                context.runInBackground ([] { throw std::runtime_error ("disk"); });
            }
            catch (const std::runtime_error&)
            {
                passedOn = true;
            }
            context.runInBackground (
                [&]
                {
                    otherThread = !juce::MessageManager::existsAndIsCurrentThread();
                    rig.steps = 1;
                    rig.user->send (10, "project.get");
                    const auto deadline = Clock::now() + std::chrono::seconds (20);
                    while (!rig.user->response (10) && Clock::now() < deadline)
                        juce::Thread::sleep (5);
                    rig.steps = 2;
                });
            return json::object();
        }));
    rig.agent->send (1, "test.files");
    CHECK (rig.batchResponse().contains ("result"));
    CHECK (passedOn);
    CHECK (otherThread);
    REQUIRE (rig.user->response (10).has_value());
    CHECK (rig.user->response (10)->step == 1);
}

TEST_CASE ("T-133 a detection asked for during a batch waits for its end, then for the tempo",
           "[commands][batch][rpc][tempo][testdevices]")
{
    Rig rig;
    rig.addSine();
    const auto file = rig.files.file ("sine.wav").getFullPathName().toStdString();
    rig.onStep = [&] (int index)
    {
        if (index == 1)
        {
            rig.user->send (10, "analysis.detectTempo", {{"filePath", file}});
            rig.user->send (11, "project.get");
        }
    };
    rig.sendBatch (longBatch (rig.midiClip (rig.track ("midi")), 10, 30));
    REQUIRE (rig.pumpUntil ([&] { return rig.user->response (11).has_value(); }));
    CHECK (rig.batchResponse().contains ("result"));
    REQUIRE (rig.pumpUntil ([&] { return rig.user->response (10).has_value(); }));
    CHECK (rig.user->response (10)->content.contains ("result"));
    CHECK (rig.user->response (10)->step == 10);
}

TEST_CASE ("T-133 a stop behind a client's own waiting detection silences playback at once",
           "[commands][rpc][tempo][transport][testdevices]")
{
    Rig rig;
    rig.addSine();
    struct Control
    {
        std::atomic<bool> begun{false}, finish{false};
    };
    const auto control = std::make_shared<Control>(); // the detecting thread may outlive this scope's end
    rig.dispatcher.context().tempoDetections().setDetectFunctionForTests (
        [control] (const juce::File&, const std::atomic<bool>& cancel) -> vibe::model::TempoDetections::Outcome
        {
            control->begun = true;
            while (!control->finish && !cancel)
                juce::Thread::sleep (2);
            return vibe::analysis::TempoDetection{};
        });
    rig.play();
    rig.user->send (1, "analysis.detectTempo",
                    {{"filePath", rig.files.file ("sine.wav").getFullPathName().toStdString()}});
    REQUIRE (rig.pumpUntil ([&] { return control->begun.load(); }));
    rig.user->send (2, "transport.stop");
    CHECK (rig.pumpUntil ([&] { return !rig.listener.audible; }, std::chrono::seconds (5)));
    CHECK_FALSE (rig.user->response (2).has_value()); // the answer keeps its place in the order
    control->finish = true;
    REQUIRE (rig.pumpUntil ([&] { return rig.user->response (2).has_value(); }));
    CHECK (rig.user->response (1).has_value());
    CHECK_FALSE (rig.playing());
    vibe::test::pumpMessageLoop (200);
    CHECK_FALSE (rig.listener.audible);
}

TEST_CASE ("T-207 AC4 a batch is rolled back when the server stops in the middle of it",
           "[commands][batch][rpc][undo][testdevices]")
{
    Rig rig;
    const auto clip = rig.midiClip (rig.track ("midi"));
    const auto before = rig.run ("project.get");
    const auto undoBefore = rig.undoSteps();
    rig.onStep = [&] (int index)
    {
        if (index == 5)
            juce::MessageManager::callAsync ([&] { rig.server.stop(); });
    };
    rig.sendBatch (longBatch (clip, 40, 20));
    REQUIRE (rig.pumpUntil ([&] { return rig.server.port() == 0; }));
    CHECK (rig.steps < 40);
    CHECK (rig.run ("project.get") == before);
    CHECK (rig.run ("notes.list", {{"clipId", clip}}).at ("notes").empty());
    CHECK (rig.undoSteps() == undoBefore);
}

TEST_CASE ("T-207 AC4 a batch gives the same as its commands one by one", "[commands][batch]")
{
    // Every new project numbers its objects the same way, so the ids of the first run are valid in the others.
    const auto id = [] (const json& result, const char* kind) { return result.at (kind).at ("id").get<std::string>(); };
    json commands = json::array();
    json results = json::array();
    json projectOneByOne;
    std::string track;
    std::string clip;
    {
        vibe::test::TestEngine engine;
        CommandDispatcher dispatcher (engine.engine());
        REQUIRE (dispatcher.dispatch ("project.new").ok());
        const auto run = [&] (const std::string& method, const json& params)
        {
            const auto result = dispatcher.dispatch (method, params);
            INFO (method << " -> " << result.toJson().dump().substr (0, 1000));
            REQUIRE (result.ok());
            commands.push_back (entry (method, params));
            results.push_back (result.value());
            return result.value();
        };
        track = id (run ("track.create", {{"kind", "midi"}}), "track");
        const auto second = id (run ("track.create", {{"kind", "midi"}}), "track");
        // Clips out of order, then moved past each other.
        const auto late = id (run ("clip.createMidi", {{"trackId", track}, {"start", 16.0}, {"length", 4.0}}), "clip");
        clip = id (run ("clip.createMidi", {{"trackId", track}, {"start", 0.0}, {"length", 4.0}}), "clip");
        run ("clip.move", {{"clipId", late}, {"start", 8.0}});
        run ("clip.move", {{"clipId", clip}, {"start", 12.0}});
        run ("notes.add",
             {{"clipId", clip},
              {"notes", json::array ({json{{"pitch", 64}, {"start", 2.0}, {"length", 1.0}, {"velocity", 90}},
                                      json{{"pitch", 60}, {"start", 0.0}, {"length", 1.0}, {"velocity", 90}}})}});
        run ("track.move", {{"trackId", second}, {"index", 0}});
        run ("mixer.setVolume", {{"trackId", track}, {"volumeDb", -6.0}});
        run ("automation.setPoints", {{"trackId", track},
                                      {"target", "volume"},
                                      {"points", json::array ({json{{"beat", 0.0}, {"value", -20.0}}})}});
        run ("mixer.adjust", {{"trackIds", json::array ({track, second})}, {"volumeDeltaDb", -2.0}});
        run ("clip.duplicate", {{"clipId", clip}});
        run ("track.duplicate", {{"trackIds", json::array ({track})}});
        projectOneByOne = dispatcher.dispatch ("project.get").value();
    }
    vibe::test::TestEngine engine;
    CommandDispatcher dispatcher (engine.engine());
    REQUIRE (dispatcher.dispatch ("project.new").ok());
    const auto batch = dispatcher.dispatch ("edit.batch", {{"commands", commands}});
    INFO (batch.toJson().dump().substr (0, 2000));
    REQUIRE (batch.ok());
    for (std::size_t i = 0; i < results.size(); ++i)
    {
        INFO (commands[i].dump());
        CHECK (batch.value().at ("results")[i] == results[i]);
    }
    auto project = dispatcher.dispatch ("project.get").value();
    CHECK (project.at ("tracks") == projectOneByOne.at ("tracks"));
}
