// T-007: in-process RpcServer tests with an IXWebSocket client (threading and serialization of commands).

// IXWebSocket first: on Windows it includes winsock2.h, which must precede windows.h.
#include <ixwebsocket/IXNetSystem.h>
#include <ixwebsocket/IXWebSocket.h>

#include "support/AudioFixtures.h"
#include "support/TestEngine.h"
#include "support/WaitingJobs.h"
#include "vibe/EngineHost.h"
#include "vibe/audio/LevelMeter.h"
#include "vibe/audio/SignalTap.h"
#include "vibe/audio/TestDevices.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/LiveNotes.h"
#include "vibe/model/LiveWatches.h"
#include "vibe/model/StretchedAudio.h"
#include "vibe/rpc/RpcServer.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <tuple>
#include <vector>

using nlohmann::json;
using vibe::commands::CommandDispatcher;
using vibe::commands::CommandSpec;
using vibe::commands::ProjectRequirement;

namespace
{
/** Runs the JUCE message loop (this thread is the message thread) until `done` or the timeout. */
bool pumpUntil (const std::function<bool()>& done, std::chrono::milliseconds timeout = std::chrono::seconds (10))
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (!done())
    {
        if (std::chrono::steady_clock::now() > deadline)
            return false;
        juce::MessageManager::getInstance()->runDispatchLoopUntil (5);
    }
    return true;
}

/** Waits without running the message loop (so queued requests stay queued). */
bool waitUntil (const std::function<bool()>& done, std::chrono::milliseconds timeout = std::chrono::seconds (10))
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (!done())
    {
        if (std::chrono::steady_clock::now() > deadline)
            return false;
        std::this_thread::sleep_for (std::chrono::milliseconds (5));
    }
    return true;
}

/** WebSocket client that collects text messages (received on IXWebSocket's thread). */
class Client final
{
public:
    explicit Client (int port, const std::string& query = {})
    {
        socket.setUrl ("ws://127.0.0.1:" + std::to_string (port) + (query.empty() ? "/" : query));
        socket.disableAutomaticReconnection();
        socket.setOnMessageCallback (
            [this] (const ix::WebSocketMessagePtr& message)
            {
                if (message->type == ix::WebSocketMessageType::Open)
                    open = true;
                else if (message->type == ix::WebSocketMessageType::Close)
                    closeCode = message->closeInfo.code;
                else if (message->type == ix::WebSocketMessageType::Error)
                {
                    const std::lock_guard lock (mutex);
                    lastError = message->errorInfo.reason;
                }
                else if (message->type == ix::WebSocketMessageType::Message)
                {
                    const std::lock_guard lock (mutex);
                    received.push_back (json::parse (message->str));
                }
            });
        socket.start();
    }

    ~Client() { socket.stop(); }

    Client (const Client&) = delete;
    Client& operator= (const Client&) = delete;

    void send (const json& message) { socket.sendText (message.dump()); }

    [[nodiscard]] std::vector<json> messages() const
    {
        const std::lock_guard lock (mutex);
        return received;
    }

    [[nodiscard]] std::string error() const
    {
        const std::lock_guard lock (mutex);
        return lastError;
    }

    std::atomic<bool> open{false};
    std::atomic<int> closeCode{0};

private:
    ix::WebSocket socket;
    mutable std::mutex mutex;
    std::vector<json> received;
    std::string lastError;
};
} // namespace

TEST_CASE ("T-007 commands run one at a time even across nested dispatch loops", "[rpc][server]")
{
    vibe::test::TestEngine testEngine;
    ix::initNetSystem();
    CommandDispatcher dispatcher (testEngine.engine());

    // test.nested spins a nested message loop like vibe::renderToWav does (ADR-012); a request that
    // arrives meanwhile must not start before test.nested has finished.
    std::vector<std::string> events;
    bool nestedRunning = false;
    bool probeOverlapped = false;

    REQUIRE (dispatcher.registerCustomCommand (CommandSpec{"test.nested", false, ProjectRequirement::none},
                                               [&] (auto&, const json&)
                                               {
                                                   events.emplace_back ("nested:start");
                                                   nestedRunning = true;
                                                   juce::MessageManager::getInstance()->runDispatchLoopUntil (500);
                                                   nestedRunning = false;
                                                   events.emplace_back ("nested:end");
                                                   return json::object();
                                               }));
    REQUIRE (dispatcher.registerCustomCommand (CommandSpec{"test.probe", false, ProjectRequirement::none},
                                               [&] (auto&, const json&)
                                               {
                                                   probeOverlapped = probeOverlapped || nestedRunning;
                                                   events.emplace_back ("probe");
                                                   return json::object();
                                               }));

    vibe::rpc::RpcServer server (dispatcher, vibe::rpc::RpcServerOptions{0});
    const auto error = server.start();
    REQUIRE_FALSE (error.has_value());
    REQUIRE (server.port() > 0);

    {
        Client client (server.port());
        const bool connected = pumpUntil ([&] { return client.open.load() && server.clientCount() == 1; });
        INFO ("client error: " << client.error());
        REQUIRE (connected);

        client.send (json{{"jsonrpc", "2.0"}, {"id", 1}, {"method", "test.nested"}});
        client.send (json{{"jsonrpc", "2.0"}, {"id", 2}, {"method", "test.probe"}});
        client.send (json{{"jsonrpc", "2.0"}, {"id", 3}, {"method", "test.probe"}});

        REQUIRE (pumpUntil ([&] { return client.messages().size() == 3; }));

        CHECK (events == std::vector<std::string>{"nested:start", "nested:end", "probe", "probe"});
        CHECK_FALSE (probeOverlapped);

        const auto messages = client.messages();
        for (std::size_t i = 0; i < messages.size(); ++i)
        {
            INFO (messages[i].dump());
            CHECK (messages[i].at ("id") == static_cast<int> (i + 1));
            CHECK (messages[i].at ("result") == json::object());
        }
    }

    // Non-mutating commands broadcast nothing.
    CHECK (server.projectVersion() == 0);
    server.stop();
    CHECK (server.port() == 0);
}

TEST_CASE ("T-007 AC3 project.changed reaches every client after the sender's response", "[rpc][server]")
{
    vibe::test::TestEngine testEngine;
    ix::initNetSystem();
    CommandDispatcher dispatcher (testEngine.engine());
    vibe::rpc::RpcServer server (dispatcher, vibe::rpc::RpcServerOptions{0});
    REQUIRE_FALSE (server.start().has_value());

    Client sender (server.port());
    Client observer (server.port());
    REQUIRE (pumpUntil ([&] { return sender.open.load() && observer.open.load() && server.clientCount() == 2; }));

    sender.send (json{{"jsonrpc", "2.0"}, {"id", 1}, {"method", "project.new"}, {"params", {{"tempoBpm", 133}}}});
    REQUIRE (pumpUntil ([&] { return sender.messages().size() == 2 && observer.messages().size() == 1; }));

    const auto senderMessages = sender.messages();
    CHECK (senderMessages[0].at ("id") == 1);
    CHECK (senderMessages[1].at ("method") == "project.changed");
    CHECK (observer.messages()[0] == senderMessages[1]);
    CHECK (senderMessages[1]["params"]["version"] == 1);
    CHECK (senderMessages[1]["params"]["project"]["tempoBpm"] == 133.0);
    CHECK (server.projectVersion() == 1);
}

TEST_CASE ("T-044 a local command (plugin editor gesture) runs in order and broadcasts project.changed",
           "[rpc][server]")
{
    vibe::test::TestEngine testEngine;
    ix::initNetSystem();
    CommandDispatcher dispatcher (testEngine.engine());
    vibe::rpc::RpcServer server (dispatcher, vibe::rpc::RpcServerOptions{0});
    REQUIRE_FALSE (server.start().has_value());

    Client observer (server.port());
    REQUIRE (pumpUntil ([&] { return observer.open.load() && server.clientCount() == 1; }));

    server.submitLocalCommand ("project.new", json{{"tempoBpm", 99}});
    server.submitLocalCommand ("transport.get", json::object()); // not mutating: no broadcast
    REQUIRE (pumpUntil ([&] { return observer.messages().size() == 1 && dispatcher.context().project() != nullptr; }));
    pumpUntil ([] { return false; }, std::chrono::milliseconds (100));

    const auto messages = observer.messages();
    REQUIRE (messages.size() == 1); // no response to anyone for a local command
    CHECK (messages[0].at ("method") == "project.changed");
    CHECK (messages[0]["params"]["cause"] == "project.new");
    CHECK (messages[0]["params"]["project"]["tempoBpm"] == 99.0);
    CHECK (server.projectVersion() == 1);
}

namespace
{
/** Messages of `client` that are project.changed notifications with `cause`. */
std::size_t changesWithCause (const Client& client, const std::string& cause)
{
    std::size_t count = 0;
    for (const auto& message : client.messages())
        if (message.value ("method", std::string()) == "project.changed" && message["params"]["cause"] == cause)
            ++count;
    return count;
}

/** Undo steps of the open project. */
int undoSteps (CommandDispatcher& dispatcher)
{
    return dispatcher.context().project()->undoManager().getUndoDescriptions().size();
}

/** Starts a project with one MIDI track through `client` and returns the track id. */
std::string newProjectWithTrack (Client& client)
{
    client.send (json{{"jsonrpc", "2.0"}, {"id", 1}, {"method", "project.new"}});
    client.send (json{{"jsonrpc", "2.0"}, {"id", 2}, {"method", "track.create"}, {"params", {{"kind", "midi"}}}});
    std::string trackId;
    REQUIRE (pumpUntil (
        [&]
        {
            for (const auto& message : client.messages())
                if (message.value ("id", 0) == 2)
                    trackId = message["result"]["track"]["id"].get<std::string>();
            return !trackId.empty();
        }));
    return trackId;
}
} // namespace

TEST_CASE ("T-101 AC3 a gesture left open by a client that disconnects is closed with one undo step",
           "[rpc][server][gestures]")
{
    vibe::test::TestEngine testEngine;
    ix::initNetSystem();
    CommandDispatcher dispatcher (testEngine.engine());
    vibe::rpc::RpcServer server (dispatcher, vibe::rpc::RpcServerOptions{0});
    REQUIRE_FALSE (server.start().has_value());

    Client observer (server.port());
    auto dragger = std::make_unique<Client> (server.port());
    REQUIRE (pumpUntil ([&] { return observer.open.load() && dragger->open.load() && server.clientCount() == 2; }));
    const auto trackId = newProjectWithTrack (*dragger);
    const auto steps = undoSteps (dispatcher);

    // The same gesture id from another client is another gesture. The observer's call is sent only after the
    // dragger's calls ran (two connections have no order between them), so the dragger's gesture starts at 0 dB.
    const auto sendVolume = [&trackId] (Client& client, int id, double volume, const char* phase)
    {
        client.send (json{
            {"jsonrpc", "2.0"},
            {"id", id},
            {"method", "mixer.setVolume"},
            {"params", {{"trackId", trackId}, {"volumeDb", volume}, {"gesture", {{"id", "drag"}, {"phase", phase}}}}}});
    };
    sendVolume (*dragger, 10, -6.0, "begin");
    sendVolume (*dragger, 11, -9.0, "update");
    REQUIRE (pumpUntil ([&] { return changesWithCause (observer, "mixer.setVolume") == 2; }));
    sendVolume (observer, 12, -3.0, "begin");
    REQUIRE (pumpUntil (
        [&] {
            return dispatcher.context().gestures().size() == 2 && changesWithCause (observer, "mixer.setVolume") == 3;
        }));
    CHECK (undoSteps (dispatcher) == steps); // live calls add no undo step

    // The dragging client goes away without "end": its gesture is closed with one undo step and project.changed.
    dragger.reset();
    REQUIRE (pumpUntil ([&] { return dispatcher.context().gestures().size() == 1; }));
    REQUIRE (pumpUntil ([&] { return changesWithCause (observer, "mixer.setVolume") == 4; }));
    CHECK (undoSteps (dispatcher) == steps + 1);

    // Its undo restores the value from before the gesture (0 dB); the observer's gesture is still open.
    const auto undo = dispatcher.dispatch ("edit.undo");
    REQUIRE (undo.ok());
    const auto project = dispatcher.dispatch ("project.get");
    CHECK (project.value()["tracks"][0]["volumeDb"] == 0.0);
}

TEST_CASE ("T-125 AC2 a note left on by a client that disconnects stops", "[rpc][server][livenotes][realtime]")
{
    vibe::test::TestEngine testEngine (vibe::AudioDeviceMode::nullRealtime);
    ix::initNetSystem();
    CommandDispatcher dispatcher (testEngine.engine());
    vibe::rpc::RpcServer server (dispatcher, vibe::rpc::RpcServerOptions{0});
    REQUIRE_FALSE (server.start().has_value());

    Client observer (server.port());
    auto player = std::make_unique<Client> (server.port());
    REQUIRE (pumpUntil ([&] { return observer.open.load() && player->open.load() && server.clientCount() == 2; }));
    const auto trackId = newProjectWithTrack (*player);
    REQUIRE (dispatcher.dispatch ("device.addInstrument", {{"trackId", trackId}}).ok());

    // The master output meter works while the transport is stopped too.
    const auto* meter = vibe::masterOutputMeter (testEngine.engine());
    REQUIRE (meter != nullptr);
    auto& notes = dispatcher.context().project()->liveNotes();
    const auto noteOn = [&trackId] (Client& client, int id, int pitch)
    {
        client.send (json{{"jsonrpc", "2.0"},
                          {"id", id},
                          {"method", "track.noteOn"},
                          {"params", {{"trackId", trackId}, {"pitch", pitch}}}});
    };
    noteOn (*player, 10, 60);
    noteOn (*player, 11, 64);
    REQUIRE (pumpUntil ([&] { return notes.count() == 2; }));
    REQUIRE (pumpUntil ([&] { return meter->read().peak[0] > 0.02f; }));

    // Another client's note of the same key goes on after the player is gone.
    noteOn (observer, 12, 60);
    REQUIRE (pumpUntil ([&] { return notes.count() == 3; }));
    player.reset();
    REQUIRE (pumpUntil ([&] { return notes.count() == 1; }));
    pumpUntil ([] { return false; }, std::chrono::milliseconds (400));
    CHECK (meter->read().peak[0] > 0.02f);

    observer.send (json{{"jsonrpc", "2.0"},
                        {"id", 13},
                        {"method", "track.noteOff"},
                        {"params", {{"trackId", trackId}, {"pitch", 60}}}});
    REQUIRE (pumpUntil ([&] { return notes.count() == 0; }));
    // The synth's release ends and the meter falls (24 dB/s) to silence.
    CHECK (pumpUntil ([&] { return meter->read().rms[0] < 1.0e-4f; }));

    // Playing notes broadcasts nothing: the observer got the two project.changed of the set-up and its two responses.
    REQUIRE (pumpUntil ([&] { return observer.messages().size() >= 4; }));
    CHECK (observer.messages().size() == 4);
}

TEST_CASE ("T-107 a disconnect whose closed gesture records nothing but splits another open gesture broadcasts "
           "project.changed",
           "[rpc][server][gestures]")
{
    vibe::test::TestEngine testEngine;
    ix::initNetSystem();
    CommandDispatcher dispatcher (testEngine.engine());
    vibe::rpc::RpcServer server (dispatcher, vibe::rpc::RpcServerOptions{0});
    REQUIRE_FALSE (server.start().has_value());

    Client observer (server.port());
    auto dragger = std::make_unique<Client> (server.port());
    REQUIRE (pumpUntil ([&] { return observer.open.load() && dragger->open.load() && server.clientCount() == 2; }));
    const auto trackId = newProjectWithTrack (*dragger);
    const auto steps = undoSteps (dispatcher);

    // The dragger's volume gesture ends where it started (records nothing when closed); the observer's pan gesture
    // has changed the pan and stays open.
    const auto gestureCall =
        [&trackId] (Client& client, int id, const char* method, const char* key, double value, const char* phase)
    {
        client.send (
            json{{"jsonrpc", "2.0"},
                 {"id", id},
                 {"method", method},
                 {"params", {{"trackId", trackId}, {key, value}, {"gesture", {{"id", "g"}, {"phase", phase}}}}}});
    };
    gestureCall (*dragger, 10, "mixer.setVolume", "volumeDb", -6.0, "begin");
    gestureCall (*dragger, 11, "mixer.setVolume", "volumeDb", 0.0, "update");
    REQUIRE (pumpUntil ([&] { return changesWithCause (observer, "mixer.setVolume") == 2; }));
    gestureCall (observer, 12, "mixer.setPan", "pan", 0.5, "begin");
    REQUIRE (pumpUntil (
        [&]
        { return dispatcher.context().gestures().size() == 2 && changesWithCause (observer, "mixer.setPan") == 1; }));
    CHECK (undoSteps (dispatcher) == steps);

    // The disconnect splits the observer's gesture (a new undo step, ADR-106): clients hear about it.
    dragger.reset();
    REQUIRE (pumpUntil ([&] { return dispatcher.context().gestures().size() == 1; }));
    REQUIRE (pumpUntil ([&] { return changesWithCause (observer, "mixer.setPan") == 2; }));
    CHECK (undoSteps (dispatcher) == steps + 1);
}

TEST_CASE ("T-101 AC3 an idle gesture is closed by the server's timer with one undo step", "[rpc][server][gestures]")
{
    vibe::test::TestEngine testEngine;
    ix::initNetSystem();
    CommandDispatcher dispatcher (testEngine.engine());
    vibe::rpc::RpcServerOptions options{0};
    options.gestureIdleTimeoutMilliseconds = 200;
    vibe::rpc::RpcServer server (dispatcher, options);
    REQUIRE_FALSE (server.start().has_value());

    Client client (server.port());
    REQUIRE (pumpUntil ([&] { return client.open.load() && server.clientCount() == 1; }));
    const auto trackId = newProjectWithTrack (client);
    const auto steps = undoSteps (dispatcher);

    client.send (
        json{{"jsonrpc", "2.0"},
             {"id", 10},
             {"method", "mixer.setPan"},
             {"params", {{"trackId", trackId}, {"pan", 0.5}, {"gesture", {{"id", "knob"}, {"phase", "begin"}}}}}});
    REQUIRE (pumpUntil ([&] { return changesWithCause (client, "mixer.setPan") == 1; }));
    CHECK (dispatcher.context().gestures().size() == 1);
    REQUIRE (pumpUntil ([&] { return changesWithCause (client, "mixer.setPan") == 2; }));
    CHECK (dispatcher.context().gestures().size() == 0);
    CHECK (undoSteps (dispatcher) == steps + 1);
    CHECK (client.closeCode.load() == 0); // the client stays connected
}

namespace
{
/** Floods the server from one client while the message thread is busy (not pumped): the client must be
    closed with 1008, while another client keeps being served afterwards. */
void checkPendingRequestLimit (vibe::rpc::RpcServerOptions options, int requests, const std::string& padding)
{
    vibe::test::TestEngine testEngine;
    ix::initNetSystem();
    CommandDispatcher dispatcher (testEngine.engine());
    options.port = 0;
    vibe::rpc::RpcServer server (dispatcher, options);
    REQUIRE_FALSE (server.start().has_value());

    Client flooder (server.port());
    Client other (server.port());
    REQUIRE (pumpUntil ([&] { return flooder.open.load() && other.open.load() && server.clientCount() == 2; }));

    for (int i = 0; i < requests; ++i)
        flooder.send (json{{"jsonrpc", "2.0"},
                           {"id", i},
                           {"method", "project.get"},
                           {"params", json::object()},
                           {"padding", padding}});

    // The message thread is not running: the requests pile up until the limit closes the flooder.
    REQUIRE (waitUntil ([&] { return flooder.closeCode.load() != 0; }));
    CHECK (flooder.closeCode.load() == 1008);

    other.send (json{{"jsonrpc", "2.0"}, {"id", 99}, {"method", "project.get"}});
    REQUIRE (pumpUntil ([&] { return !other.messages().empty(); }));
    CHECK (other.messages().back().at ("id") == 99);
    CHECK (pumpUntil ([&] { return server.clientCount() == 1; })); // the flooder is gone
}
} // namespace

TEST_CASE ("T-007 limit: too many pending requests close the client with 1008", "[rpc][server][limits]")
{
    vibe::rpc::RpcServerOptions options;
    options.maxPendingRequestsPerClient = 4;
    checkPendingRequestLimit (options, 10, "");
}

TEST_CASE ("T-007 limit: too many pending request bytes close the client with 1008", "[rpc][server][limits]")
{
    vibe::rpc::RpcServerOptions options;
    options.maxPendingRequestBytesPerClient = 4096;
    checkPendingRequestLimit (options, 3, std::string (2000, 'x'));
}

namespace
{
/** T-132: an RPC server whose project has a warped clip; its stretching, and any later one, waits for `released`. */
struct WarpedServer
{
    std::atomic<bool> released{false};
    std::atomic<bool> failing{false};
    std::atomic<int> stretches{0};
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher{testEngine.engine()};
    std::string clip, track;
    std::unique_ptr<vibe::rpc::RpcServer> server;
    std::unique_ptr<Client> agent, user;

    explicit WarpedServer (vibe::AudioDeviceMode audioDevice = vibe::AudioDeviceMode::none)
        : testEngine (audioDevice)
    {
        ix::initNetSystem();
        cache().setHooksForTests (
            {[this] (const juce::File& source, const juce::File& destination, const vibe::audio::StretchSettings&,
                     const std::atomic<bool>& cancel, std::atomic<std::int64_t>&)
             {
                 ++stretches;
                 while (!released && !cancel)
                     std::this_thread::sleep_for (std::chrono::milliseconds (2));
                 vibe::audio::StretchResult result;
                 if (cancel)
                     return result; // the test may be writing the source again
                 if (failing)
                     result.error = "no luck";
                 else
                     result.ok = source.copyFileTo (destination);
                 return result;
             },
             {}});
        newWarpedProject (120);
    }

    ~WarpedServer()
    {
        agent.reset();
        user.reset();
        server.reset();
    }

    vibe::model::StretchedAudioCache& cache() { return *vibe::stretchedAudioCache (testEngine.engine()); }
    juce::File file (const char* name) { return testEngine.tempDir().file (name); }
    std::string path (const char* name) { return file (name).getFullPathName().toStdString(); }

    json run (const char* method, const json& params = json::object())
    {
        const auto result = dispatcher.dispatch (method, params);
        INFO (method << " -> " << result.toJson().dump());
        REQUIRE (result.ok());
        return result.value();
    }

    void newWarpedProject (double sourceBpm)
    {
        const auto wav = file ("sine.wav");
        REQUIRE (vibe::test::writeWav (wav, vibe::test::sineBuffer (1.0, 440.0, 48000.0, 1), 48000.0, 24));
        run ("project.new", {{"tempoBpm", 90}});
        track = run ("track.create", {{"kind", "audio"}}).at ("track").at ("id").get<std::string>();
        clip = run ("clip.importAudio", {{"trackId", track}, {"filePath", path ("sine.wav")}, {"start", 0}})
                   .at ("clip")
                   .at ("id")
                   .get<std::string>();
        run ("clip.setWarp", {{"clipId", clip}, {"enabled", true}, {"sourceBpm", sourceBpm}});
    }

    void start()
    {
        server = std::make_unique<vibe::rpc::RpcServer> (dispatcher, vibe::rpc::RpcServerOptions{0});
        REQUIRE_FALSE (server->start().has_value());
        agent = std::make_unique<Client> (server->port());
        user = std::make_unique<Client> (server->port());
        REQUIRE (pumpUntil ([&] { return agent->open.load() && user->open.load() && server->clientCount() == 2; }));
    }

    static void send (Client& client, int id, const std::string& method, const json& params = json::object())
    {
        client.send ({{"jsonrpc", "2.0"}, {"id", id}, {"method", method}, {"params", params}});
    }

    /** The responses so far, in order. */
    static std::vector<json> responses (const Client& client)
    {
        std::vector<json> found;
        for (const auto& message : client.messages())
            if (message.contains ("id"))
                found.push_back (message);
        return found;
    }

    /** Sends a request and waits for the client's next response, which must be a success. */
    static void succeeds (Client& client, int id, const std::string& method, const json& params = json::object())
    {
        const auto before = responses (client).size();
        send (client, id, method, params);
        REQUIRE (pumpUntil ([&] { return responses (client).size() > before; }));
        const auto response = responses (client).back();
        INFO (method << " -> " << response.dump());
        CHECK (response.at ("id") == id);
        REQUIRE (response.contains ("result"));
    }

    static std::string errorCode (const json& response)
    {
        return response.contains ("error") ? response["error"]["data"]["code"].get<std::string>() : "none";
    }
};
} // namespace

namespace
{
/** T-213: requests behind a render run when it has begun, so the answer to the render with this id comes at some point
    after them. Puts it where it was asked for; the others stay in the order in which they came. */
std::vector<json> withRenderFirst (std::vector<json> responses, int renderId)
{
    const auto isRender = [renderId] (const json& response) { return response.at ("id") == renderId; };
    const auto render = std::find_if (responses.begin(), responses.end(), isRender);
    const auto behind = std::find_if (responses.begin(), responses.end(),
                                      [&] (const json& response) { return response.at ("id") == renderId + 1; });
    if (render != responses.end() && behind < render)
        std::rotate (behind, render, std::next (render));
    return responses;
}
} // namespace

TEST_CASE ("T-132 a render that waits for stretched audio holds up only its own client", "[rpc][server][clip-warp]")
{
    WarpedServer s;
    s.start();
    s.send (*s.agent, 1, "project.render", {{"path", s.path ("out.wav")}});
    s.send (*s.agent, 2, "transport.get");
    pumpUntil ([] { return false; }, std::chrono::milliseconds (200));
    s.succeeds (*s.user, 1, "transport.stop");
    CHECK (s.responses (*s.agent).empty()); // its later request keeps its place behind the render

    s.released = true;
    REQUIRE (pumpUntil ([&] { return s.responses (*s.agent).size() == 2; }));
    const auto responses = withRenderFirst (s.responses (*s.agent), 1);
    for (int i = 0; i < 2; ++i)
    {
        const auto& response = responses[static_cast<std::size_t> (i)];
        CHECK (response.at ("id") == i + 1);
        CHECK (response.contains ("result"));
    }
    // Every client hears of the finished stretch.
    const auto announced = [] (const Client& client)
    {
        for (const auto& message : client.messages())
            if (message.value ("method", "") == "project.changed" &&
                message["params"].value ("reason", json::object()).value ("code", "") == "warpStateChanged")
                return message["params"]["project"]["tracks"][0]["clips"][0]["warp"]["state"] == "ready";
        return false;
    };
    CHECK (pumpUntil ([&] { return announced (*s.user) && announced (*s.agent); }));
}

TEST_CASE ("T-132 a waiting render fails when another client replaces the project", "[rpc][server][clip-warp]")
{
    WarpedServer s;
    std::string method;
    json params = json::object();
    SECTION ("project.open")
    {
        s.run ("project.save", {{"path", s.path ("other.vibe")}});
        s.newWarpedProject (100);
        method = "project.open";
        params = {{"path", s.path ("other.vibe")}};
    }
    SECTION ("project.new")
    {
        method = "project.new";
    }
    SECTION ("version.switch")
    {
        s.run ("project.save", {{"path", s.path ("song.vibe")}});
        s.run ("version.save", {{"name", "one"}});
        s.run ("transport.setTempo", {{"tempoBpm", 100}});
        method = "version.switch";
        params = {{"id", "v1"}};
    }
    SECTION ("version.toggleAB")
    {
        s.run ("project.save", {{"path", s.path ("song.vibe")}});
        s.run ("version.save", {{"name", "one"}});
        s.run ("transport.setTempo", {{"tempoBpm", 100}});
        s.run ("version.save", {{"name", "two"}});
        s.run ("version.setAB", {{"a", "v1"}, {"b", "v2"}});
        method = "version.toggleAB";
    }
    CAPTURE (method);
    const auto old = s.file ("old.wav");
    REQUIRE (old.replaceWithText ("the previous export"));

    s.start();
    s.send (*s.agent, 1, "export.audio", {{"path", s.path ("old.wav")}, {"format", "wav"}, {"start", 0}, {"end", 2}});
    // Sent together with the export, so meant for the same project.
    s.send (*s.agent, 2, "project.render", {{"path", s.path ("new.wav")}, {"start", 0}, {"end", 2}});
    s.send (*s.agent, 3, "analysis.analyze", {{"start", 0}, {"end", 2}});
    s.send (*s.agent, 4, "transport.get");
    pumpUntil ([] { return false; }, std::chrono::milliseconds (200));
    REQUIRE (s.responses (*s.agent).empty());
    s.succeeds (*s.user, 1, method, params);

    // At once, although nothing is stretched yet.
    REQUIRE (pumpUntil ([&] { return s.responses (*s.agent).size() == 4; }));
    const auto responses = s.responses (*s.agent);
    for (std::size_t i = 0; i < 4; ++i)
    {
        INFO (responses[i].dump());
        CHECK (responses[i].at ("id") == static_cast<int> (i) + 1);
        CHECK (s.errorCode (responses[i]) == "project_changed");
    }
    CHECK (old.loadFileAsString() == "the previous export");
    CHECK_FALSE (s.file ("new.wav").exists());

    // A new request is about the project that is open now.
    s.released = true;
    s.succeeds (*s.agent, 5, "project.render", {{"path", s.path ("new.wav")}, {"start", 0}, {"end", 2}});
    CHECK (s.file ("new.wav").existsAsFile());
}

TEST_CASE ("T-132 requests behind a waiting render leave a project that another client opened alone",
           "[rpc][server][clip-warp]")
{
    WarpedServer s;
    s.run ("project.save", {{"path", s.path ("other.vibe")}});
    const auto otherTrack = s.track;
    s.newWarpedProject (100);
    REQUIRE (s.track == otherTrack); // the same id in both projects, so the mix-up would go unnoticed

    s.start();
    const std::vector<std::pair<std::string, json>> requests{
        {"project.render", {{"path", s.path ("out.wav")}}},
        {"track.delete", {{"trackId", s.track}}},
        {"edit.batch",
         {{"commands", json::array ({{{"method", "track.delete"}, {"params", {{"trackId", s.track}}}}})}}},
        {"project.save", {{"path", s.path ("mine.vibe")}}},
        {"project.save", json::object()},
        {"version.save", {{"name", "mine"}}},
        {"project.get", json::object()},
        {"settings.get", json::object()}, // not about the project
    };
    for (std::size_t i = 0; i < requests.size(); ++i)
        s.send (*s.agent, static_cast<int> (i), requests[i].first, requests[i].second);
    pumpUntil ([] { return false; }, std::chrono::milliseconds (200));
    REQUIRE (s.responses (*s.agent).empty());
    s.succeeds (*s.user, 1, "project.open", {{"path", s.path ("other.vibe")}});
    const auto opened = s.run ("project.get");

    REQUIRE (pumpUntil ([&] { return s.responses (*s.agent).size() == requests.size(); }));
    const auto responses = s.responses (*s.agent);
    for (std::size_t i = 0; i < requests.size(); ++i)
    {
        INFO (requests[i].first << " -> " << responses[i].dump());
        CHECK (responses[i].at ("id") == static_cast<int> (i));
        CHECK (s.errorCode (responses[i]) == (requests[i].first == "settings.get" ? "none" : "project_changed"));
    }
    CHECK (s.run ("project.get") == opened);
    CHECK (s.run ("version.list").at ("versions").empty());
    CHECK_FALSE (s.file ("mine.vibe").exists());
    CHECK_FALSE (s.file ("out.wav").exists());

    s.succeeds (*s.agent, 100, "track.delete", {{"trackId", s.track}}); // sent now, so meant for this project
}

TEST_CASE ("T-132 a waiting client's own project.open decides which project its later requests are for",
           "[rpc][server][clip-warp]")
{
    WarpedServer s;
    s.run ("project.save", {{"path", s.path ("other.vibe")}});
    s.newWarpedProject (100);
    s.start();
    s.send (*s.agent, 1, "project.render", {{"path", s.path ("out.wav")}});
    s.send (*s.agent, 2, "project.open", {{"path", s.path ("missing.vibe")}});
    s.send (*s.agent, 3, "track.delete", {{"trackId", s.track}});
    s.send (*s.agent, 4, "project.open", {{"path", s.path ("other.vibe")}});
    s.send (*s.agent, 5, "track.delete", {{"trackId", s.track}});
    pumpUntil ([] { return false; }, std::chrono::milliseconds (200));
    REQUIRE (s.responses (*s.agent).empty());
    s.succeeds (*s.user, 1, "project.new");

    REQUIRE (pumpUntil ([&] { return s.responses (*s.agent).size() == 5; }));
    const auto responses = s.responses (*s.agent);
    CAPTURE (responses);
    CHECK (s.errorCode (responses[0]) == "project_changed");
    CHECK (responses[1].contains ("error"));
    CHECK (s.errorCode (responses[1]) != "project_changed");
    CHECK (s.errorCode (responses[2]) == "project_changed"); // the open before it failed
    CHECK (responses[3].contains ("result"));
    CHECK (responses[4].contains ("result"));
    CHECK (s.run ("project.get").at ("tracks").empty());
}

TEST_CASE ("T-132 transport buttons and live notes work at once while another client's render waits",
           "[rpc][server][clip-warp][livenotes][midi][realtime]")
{
    WarpedServer s (vibe::AudioDeviceMode::test);
    const auto synth = s.run ("track.create", {{"kind", "midi"}}).at ("track").at ("id").get<std::string>();
    s.run ("device.addInstrument", {{"trackId", synth}});
    REQUIRE (pumpUntil ([&] { return !s.run ("midi.listInputs").at ("inputs").empty(); }));
    s.start();
    auto& notes = s.dispatcher.context().project()->liveNotes();
    const auto* meter = vibe::masterOutputMeter (s.testEngine.engine());
    REQUIRE (meter != nullptr);
    const auto playing = [&] { return s.run ("transport.get").at ("playing").get<bool>(); };
    const auto press = [&] (std::uint8_t mmcCommand)
    {
        vibe::audio::TestMidiEvent event;
        event.bytes = {0xF0, 0x7F, 0x7F, 0x06, mmcCommand, 0xF7};
        event.size = 6;
        const auto result = s.testEngine.engineHost().testDevices()->midiInput().inject ({&event, 1}, true);
        INFO (result.error);
        REQUIRE (result.error.empty());
    };

    s.send (*s.agent, 1, "track.noteOn", {{"trackId", synth}, {"pitch", 72}});
    REQUIRE (pumpUntil ([&] { return notes.count() == 1; }));
    s.send (*s.agent, 2, "project.render", {{"path", s.path ("out.wav")}});
    pumpUntil ([] { return false; }, std::chrono::milliseconds (200));
    REQUIRE (s.responses (*s.agent).size() == 1);

    // The waiting client goes away: its note ends now, not when the render has run.
    s.agent.reset();
    REQUIRE (pumpUntil ([&] { return notes.count() == 0; }));
    CHECK_FALSE (s.file ("out.wav").exists());
    REQUIRE (pumpUntil ([&] { return meter->read().rms[0] < 1.0e-4f; }));

    s.succeeds (*s.user, 1, "track.noteOn", {{"trackId", synth}, {"pitch", 60}});
    CHECK (pumpUntil ([&] { return meter->read().peak[0] > 0.02f; }));
    s.succeeds (*s.user, 2, "track.noteOff", {{"trackId", synth}, {"pitch", 60}});
    CHECK (notes.count() == 0);

    press (0x02); // MMC play
    CHECK (pumpUntil (playing));
    press (0x01); // MMC stop
    CHECK (pumpUntil ([&] { return !playing(); }));

    // All of that happened during the wait.
    CHECK_FALSE (s.file ("out.wav").exists());
    s.released = true;
    CHECK (pumpUntil ([&] { return s.file ("out.wav").existsAsFile(); }));
}

TEST_CASE ("T-132 a note ends at once although its own client's render waits", "[rpc][server][clip-warp][livenotes]")
{
    WarpedServer s (vibe::AudioDeviceMode::nullRealtime);
    const auto synth = s.run ("track.create", {{"kind", "midi"}}).at ("track").at ("id").get<std::string>();
    s.run ("device.addInstrument", {{"trackId", synth}});
    s.start();
    auto& notes = s.dispatcher.context().project()->liveNotes();
    const auto key = [&] (int pitch) { return json{{"trackId", synth}, {"pitch", pitch}}; };
    s.succeeds (*s.agent, 1, "track.noteOn", key (60));
    s.succeeds (*s.agent, 2, "track.noteOn", key (64));
    REQUIRE (notes.count() == 2);

    s.send (*s.agent, 3, "project.render", {{"path", s.path ("out.wav")}});
    s.send (*s.agent, 4, "track.noteOn", key (67));
    s.send (*s.agent, 5, "track.playNote", key (69));
    s.send (*s.agent, 6, "track.noteOff", key (67)); // their notes have not started yet: these keep their place
    s.send (*s.agent, 7, "track.noteOff", key (69));
    s.send (*s.agent, 8, "transport.get");
    s.send (*s.agent, 9, "track.noteOff", key (60));
    REQUIRE (pumpUntil ([&] { return s.responses (*s.agent).size() == 3; }));
    CHECK (s.responses (*s.agent).back().at ("id") == 9);
    CHECK (s.responses (*s.agent).back().at ("result") == json{{"stopped", true}});
    CHECK (notes.count() == 1); // the other key is still held
    pumpUntil ([] { return false; }, std::chrono::milliseconds (200));
    CHECK (s.responses (*s.agent).size() == 3);
    CHECK_FALSE (s.file ("out.wav").exists());

    s.released = true;
    REQUIRE (pumpUntil ([&] { return s.responses (*s.agent).size() == 9; }));
    const auto responses = withRenderFirst (s.responses (*s.agent), 3);
    for (std::size_t i = 3; i < responses.size(); ++i)
    {
        INFO (responses[i].dump());
        CHECK (responses[i].at ("id") == static_cast<int> (i)); // 3 to 8, in order
        REQUIRE (responses[i].contains ("result"));
    }
    CHECK (responses[6].at ("result") == json{{"stopped", true}});
    CHECK (responses[7].at ("result") == json{{"stopped", true}});
}

TEST_CASE ("T-132 analysing or exporting a group waits for the warped clips in it", "[rpc][server][clip-warp][groups]")
{
    WarpedServer s;
    const auto inner = s.run ("track.group", {{"trackIds", {s.track}}}).at ("group").at ("id").get<std::string>();
    const auto outer = s.run ("track.group", {{"trackIds", {inner}}}).at ("group").at ("id").get<std::string>();
    const auto listed = GENERATE_COPY (inner, outer);
    const auto other = s.run ("track.create", {{"kind", "audio"}}).at ("track").at ("id").get<std::string>();
    const auto otherGroup = s.run ("track.group", {{"trackIds", {other}}}).at ("group").at ("id").get<std::string>();
    s.start();

    // Nothing in the other group is warped.
    s.succeeds (*s.user, 1, "analysis.analyze",
                {{"target", "tracks"}, {"trackIds", {otherGroup}}, {"start", 0}, {"end", 1}});
    s.succeeds (
        *s.user, 2, "export.audio",
        {{"path", s.path ("other.wav")}, {"format", "wav"}, {"trackIds", {otherGroup}}, {"start", 0}, {"end", 1}});

    s.send (*s.agent, 1, "analysis.analyze", {{"target", "tracks"}, {"trackIds", {listed}}, {"start", 0}, {"end", 1}});
    s.send (*s.user, 3, "export.audio",
            {{"path", s.path ("group.wav")}, {"format", "wav"}, {"trackIds", {listed}}, {"start", 0}, {"end", 1}});
    pumpUntil ([] { return false; }, std::chrono::milliseconds (200));
    CHECK (s.responses (*s.agent).empty());
    CHECK (s.responses (*s.user).size() == 2);

    s.released = true;
    REQUIRE (pumpUntil ([&] { return s.responses (*s.agent).size() == 1 && s.responses (*s.user).size() == 3; }));
    for (const auto& response : {s.responses (*s.agent).back(), s.responses (*s.user).back()})
    {
        INFO (response.dump());
        CHECK (response.contains ("result"));
    }
    CHECK (s.file ("group.wav").existsAsFile());
}

TEST_CASE ("T-132 a client may render, open another project and render that one", "[rpc][server][clip-warp]")
{
    WarpedServer s;
    s.run ("project.save", {{"path", s.path ("other.vibe")}});
    s.newWarpedProject (100);
    s.start();
    s.send (*s.agent, 1, "project.render", {{"path", s.path ("first.wav")}});
    s.send (*s.agent, 2, "project.open", {{"path", s.path ("other.vibe")}});
    s.send (*s.agent, 3, "project.render", {{"path", s.path ("second.wav")}});
    pumpUntil ([] { return false; }, std::chrono::milliseconds (200));
    CHECK (s.responses (*s.agent).empty());
    s.released = true;
    REQUIRE (pumpUntil ([&] { return s.responses (*s.agent).size() == 3; }));
    for (const auto& response : s.responses (*s.agent))
    {
        INFO (response.dump());
        CHECK (response.contains ("result"));
    }
    CHECK (s.file ("first.wav").existsAsFile());
    CHECK (s.file ("second.wav").existsAsFile());
}

TEST_CASE ("T-132 a render has one wait limit and never holds up other clients", "[rpc][server][clip-warp]")
{
    using Clock = std::chrono::steady_clock;
    const auto secondsSince = [] (Clock::time_point start)
    { return std::chrono::duration<double> (Clock::now() - start).count(); };
    constexpr double limit = 2.0;

    WarpedServer s;
    s.cache().setWaitLimitSeconds (limit);
    s.start();
    const auto start = Clock::now();
    s.send (*s.agent, 1, "project.render", {{"path", s.path ("out.wav")}});
    s.send (*s.agent, 2, "project.render", {{"path", s.path ("out.wav")}});
    pumpUntil ([] { return false; }, std::chrono::milliseconds (1500));
    REQUIRE (s.responses (*s.agent).empty());
    s.succeeds (*s.user, 1, "transport.setTempo", {{"tempoBpm", 100}}); // another copy is needed now

    REQUIRE (pumpUntil ([&] { return s.responses (*s.agent).size() == 2; }));
    const auto waited = secondsSince (start);
    CAPTURE (waited);
    CHECK (waited >= limit);
    CHECK (waited < 2 * limit); // no second wait, neither for the new copy nor for the second request
    for (const auto& response : s.responses (*s.agent))
    {
        CHECK (s.errorCode (response) == "still_stretching");
        CHECK (response["error"]["data"]["clipIds"] == json{s.clip});
    }
    CHECK_FALSE (s.file ("out.wav").exists());
}

TEST_CASE ("T-213 the time to wait for stretched audio does not run while a request in front waits for a render",
           "[rpc][server][clip-warp]")
{
    WarpedServer s;
    const auto other = s.run ("track.create", {{"kind", "audio"}}).at ("track").at ("id").get<std::string>();
    s.cache().setWaitLimitSeconds (5.0);
    s.start();
    vibe::test::WaitingJobs jobs (s.dispatcher.backgroundJobs(), vibe::commands::BackgroundJobs::maxJobs);
    // The first waits for a free place (nothing in it is warped), the others behind it.
    s.send (*s.agent, 1, "analysis.analyze", {{"target", "tracks"}, {"trackIds", {other}}, {"start", 0}, {"end", 1}});
    s.send (*s.agent, 2, "clip.setWarp", {{"clipId", s.clip}, {"enabled", true}, {"sourceBpm", 110}});
    s.send (*s.agent, 3, "analysis.analyze", {{"start", 0}, {"end", 1}});
    pumpUntil ([] { return false; }, std::chrono::milliseconds (5500)); // longer than the limit
    REQUIRE (s.responses (*s.agent).empty());

    jobs.release();
    REQUIRE (pumpUntil ([&] { return s.responses (*s.agent).size() == 2; }));
    pumpUntil ([] { return false; }, std::chrono::milliseconds (200));
    CHECK (s.responses (*s.agent).size() == 2); // the last one waits for the stretched audio now
    s.released = true;
    REQUIRE (pumpUntil ([&] { return s.responses (*s.agent).size() == 3; }));
    for (const auto& response : s.responses (*s.agent))
    {
        INFO (response.dump());
        CHECK (response.contains ("result"));
    }
}

TEST_CASE ("T-132 a waiting render tries a failed stretch again once", "[rpc][server][clip-warp]")
{
    WarpedServer s;
    s.failing = true;
    s.released = true;
    REQUIRE (pumpUntil ([&] { return s.run ("project.get")["tracks"][0]["clips"][0]["warp"]["state"] == "failed"; }));
    CHECK (s.stretches == 1);
    s.start();
    s.send (*s.agent, 1, "project.render", {{"path", s.path ("out.wav")}});
    REQUIRE (pumpUntil ([&] { return s.responses (*s.agent).size() == 1; }));
    CHECK (s.errorCode (s.responses (*s.agent)[0]) == "io_error");
    CHECK (s.stretches == 2);

    s.failing = false;
    s.succeeds (*s.agent, 2, "project.render", {{"path", s.path ("out.wav")}});
    CHECK (s.stretches == 3);
}

namespace
{
/** Notifications `method` that the client got. */
std::vector<json> notificationsOf (const Client& client, const std::string& method)
{
    std::vector<json> result;
    for (const auto& message : client.messages())
        if (message.value ("method", std::string()) == method)
            result.push_back (message.at ("params"));
    return result;
}

/** Sends a request and waits for its result. */
json resultOf (Client& client, int id, const std::string& method, const json& params = json::object())
{
    client.send (json{{"jsonrpc", "2.0"}, {"id", id}, {"method", method}, {"params", params}});
    json response;
    REQUIRE (pumpUntil (
        [&]
        {
            for (const auto& message : client.messages())
                if (message.value ("id", 0) == id)
                    response = message;
            return !response.is_null();
        }));
    INFO (method << " -> " << response.dump());
    REQUIRE (response.contains ("result"));
    return response.at ("result");
}
} // namespace

TEST_CASE ("T-127 AC3 only watching clients get live.data, about 30 per second, until they stop or disconnect",
           "[rpc][server][live][realtime]")
{
    vibe::test::TestEngine testEngine (vibe::AudioDeviceMode::nullRealtime);
    ix::initNetSystem();
    CommandDispatcher dispatcher (testEngine.engine());
    vibe::rpc::RpcServer server (dispatcher, vibe::rpc::RpcServerOptions{0});
    REQUIRE_FALSE (server.start().has_value());

    Client other (server.port());
    auto watcher = std::make_unique<Client> (server.port());
    REQUIRE (pumpUntil ([&] { return other.open.load() && watcher->open.load() && server.clientCount() == 2; }));
    const auto trackId = newProjectWithTrack (*watcher);
    const auto synth = resultOf (*watcher, 10, "device.addInstrument", {{"trackId", trackId}});
    const auto eq = resultOf (*watcher, 11, "device.addEffect", {{"trackId", trackId}, {"pluginId", "eq"}})
                        .at ("device")
                        .at ("id")
                        .get<std::string>();
    resultOf (*watcher, 12, "track.noteOn", {{"trackId", trackId}, {"pitch", 69}});
    pumpUntil ([] { return false; }, std::chrono::milliseconds (200));
    CHECK (notificationsOf (*watcher, "live.data").empty());

    CHECK (resultOf (*watcher, 13, "live.watch", {{"deviceId", eq}}).at ("frequencies").size() == 240);
    REQUIRE (pumpUntil (
        [&]
        {
            const auto data = notificationsOf (*watcher, "live.data");
            return !data.empty() && data.back().at ("output").at ("peakDb") > -40.0;
        }));
    const auto before = notificationsOf (*watcher, "live.data").size();
    const auto start = std::chrono::steady_clock::now();
    pumpUntil ([] { return false; }, std::chrono::seconds (2));
    const auto data = notificationsOf (*watcher, "live.data");
    const std::chrono::duration<double> seconds = std::chrono::steady_clock::now() - start;
    const auto rate = static_cast<double> (data.size() - before) / seconds.count();
    INFO (rate << " per second, " << data.back().dump().size() << " bytes");
    CHECK (rate > 15.0); // 30 on a machine that is not overloaded
    CHECK (rate < 32.0);
    CHECK (data.back().at ("deviceId") == eq);
    CHECK (data.back().dump().size() < 5000);
    CHECK (notificationsOf (other, "live.data").empty());

    // A second watch of another client; the first one stops.
    resultOf (other, 20, "live.watch", {{"trackId", trackId}});
    REQUIRE (pumpUntil ([&] { return !notificationsOf (other, "live.data").empty(); }));
    CHECK (notificationsOf (other, "live.data").back().at ("trackId") == trackId);
    CHECK (resultOf (*watcher, 14, "live.unwatch", {{"deviceId", eq}}).at ("stopped") == true);
    pumpUntil ([] { return false; }, std::chrono::milliseconds (100));
    const auto last = notificationsOf (*watcher, "live.data").size();
    pumpUntil ([] { return false; }, std::chrono::milliseconds (300));
    CHECK (notificationsOf (*watcher, "live.data").size() == last);

    // live.getData waits for sound in a nested message loop: the stream and the answers of all clients go on.
    Client agent (server.port(), "/?access=read");
    REQUIRE (pumpUntil ([&] { return agent.open.load(); }));
    const auto streamed = notificationsOf (other, "live.data").size();
    const auto measured = resultOf (agent, 30, "live.getData", {{"deviceId", eq}});
    CHECK (measured.at ("output").at ("peakDb") > -40.0);
    CHECK (measured.at ("output").at ("spectrum").size() == 30);
    CHECK (notificationsOf (other, "live.data").size() >= streamed + 2);
    CHECK (notificationsOf (agent, "live.data").empty());

    // Disconnecting ends the client's watches, and only its own.
    resultOf (*watcher, 15, "live.watch", {{"deviceId", eq}});
    auto& watches = dispatcher.context().project()->liveWatches();
    const vibe::model::LiveTarget eqTarget{vibe::model::LiveTarget::Kind::device, eq};
    const auto eqTap = vibe::deviceTaps (testEngine.engine())
                           ->tapFor (dispatcher.context().project()->edit(),
                                     tracktion::EditItemID::fromString (juce::String (eqTarget.id)));
    CHECK (eqTap->isActive());
    watcher.reset();
    REQUIRE (pumpUntil ([&] { return !eqTap->isActive(); }));
    CHECK_FALSE (watches.empty());

    server.stop();
    CHECK (watches.empty());
}

TEST_CASE ("T-127 live.ended follows the project.changed that removed the target or replaced the project",
           "[rpc][server][live]")
{
    vibe::test::TestEngine testEngine;
    ix::initNetSystem();
    CommandDispatcher dispatcher (testEngine.engine());
    vibe::rpc::RpcServer server (dispatcher, vibe::rpc::RpcServerOptions{0});
    REQUIRE_FALSE (server.start().has_value());

    Client watcher (server.port());
    Client editor (server.port());
    REQUIRE (pumpUntil ([&] { return watcher.open.load() && editor.open.load() && server.clientCount() == 2; }));
    const auto trackId = newProjectWithTrack (editor);
    const auto eq = resultOf (editor, 10, "device.addEffect", {{"trackId", trackId}, {"pluginId", "eq"}})
                        .at ("device")
                        .at ("id")
                        .get<std::string>();
    resultOf (watcher, 1, "live.watch", {{"deviceId", eq}});
    resultOf (watcher, 2, "live.watch", {{"trackId", "master"}});

    /** Waits for live.ended number `count`: the project.changed with this cause came before it. */
    const auto endedAfter = [&] (std::size_t count, const std::string& cause)
    {
        REQUIRE (pumpUntil ([&] { return notificationsOf (watcher, "live.ended").size() == count; }));
        std::string latestCause;
        std::string causeAtEnd;
        for (const auto& message : watcher.messages())
        {
            const auto method = message.value ("method", std::string());
            if (method == "project.changed")
                latestCause = message.at ("params").at ("cause").get<std::string>();
            else if (method == "live.ended")
                causeAtEnd = latestCause;
        }
        CHECK (causeAtEnd == cause);
    };
    resultOf (editor, 11, "edit.undo"); // removes the EQ
    endedAfter (1, "edit.undo");
    CHECK (notificationsOf (watcher, "live.ended").back() == json{{"deviceId", eq}});

    resultOf (editor, 12, "project.new");
    endedAfter (2, "project.new");
    CHECK (notificationsOf (watcher, "live.ended").back() == json{{"trackId", "master"}});
    CHECK (notificationsOf (editor, "live.ended").empty());
    CHECK (dispatcher.context().project()->liveWatches().empty());
}

namespace
{
/** T-133: a server whose project has an unwarped clip; detecting a tempo waits for `detected`. */
struct DetectingServer : WarpedServer
{
    /** Shared with the detecting thread, which ends after this object's own members. */
    struct Control
    {
        std::atomic<bool> detected{false};
        std::atomic<int> detections{0};
    };
    const std::shared_ptr<Control> control = std::make_shared<Control>();
    std::atomic<bool>& detected = control->detected;
    std::atomic<int>& detections = control->detections;

    DetectingServer()
    {
        released = true;
        run ("clip.setWarp", {{"clipId", clip}, {"enabled", false}});
        dispatcher.context().tempoDetections().setDetectFunctionForTests (
            [shared = control] (const juce::File&,
                                const std::atomic<bool>& cancel) -> vibe::model::TempoDetections::Outcome
            {
                ++shared->detections;
                while (!shared->detected && !cancel)
                    std::this_thread::sleep_for (std::chrono::milliseconds (2));
                vibe::analysis::TempoDetection result;
                result.bpm = result.slowestBpm = result.fastestBpm = 77.0;
                result.confidence = 0.9;
                result.beats = {0.0, 10.0};
                return result;
            });
    }
    ~DetectingServer() { detected = true; }
};
} // namespace

TEST_CASE ("T-133 a client that waits for a tempo does not hold up others", "[rpc][server][tempo]")
{
    DetectingServer s;
    s.start();
    const json warp{{"clipId", s.clip}, {"enabled", true}};
    const std::vector<std::pair<std::string, json>> requests{
        {"analysis.detectTempo", json{{"filePath", s.path ("sine.wav")}}},
        {"analysis.detectTempo", json{{"clipId", s.clip}}},
        {"clip.setWarp", warp},
        {"edit.batch", json{{"commands", json::array ({json{{"method", "clip.setWarp"}, {"params", warp}}})}}}};
    const auto [method, params] = requests[static_cast<std::size_t> (GENERATE (0, 1, 2, 3))];
    CAPTURE (method);
    s.send (*s.agent, 1, method, params);
    s.send (*s.agent, 2, "transport.get");
    REQUIRE (pumpUntil ([&] { return s.detections == 1; }));
    s.succeeds (*s.user, 1, "transport.setTempo", {{"tempoBpm", 100}});
    CHECK (s.responses (*s.agent).empty()); // its later request keeps its place

    s.detected = true;
    REQUIRE (pumpUntil ([&] { return s.responses (*s.agent).size() == 2; }));
    const auto response = s.responses (*s.agent).front();
    INFO (response.dump());
    CHECK (response.at ("id") == 1);
    REQUIRE (response.contains ("result"));
    if (method == "analysis.detectTempo")
        CHECK (response["result"]["bpm"] == 77.0);
    else
        CHECK (s.run ("project.get")["tracks"][0]["clips"][0]["warp"]["sourceBpm"] == 77.0);
    CHECK (s.detections == 1);
}

TEST_CASE ("T-213 AC1 a render and a tempo detection hold up neither each other nor other clients",
           "[rpc][server][tempo][render]")
{
    DetectingServer s;
    REQUIRE (s.file ("sine.wav").copyFileTo (s.file ("other.wav")));
    s.start();
    vibe::test::WaitingJobs jobs (s.dispatcher.backgroundJobs(), 1); // a render that is not done yet
    s.send (*s.agent, 1, "analysis.detectTempo", {{"filePath", s.path ("sine.wav")}});
    REQUIRE (pumpUntil ([&] { return s.detections == 1; })); // does not wait for the render
    s.succeeds (*s.user, 1, "transport.stop");
    s.succeeds (*s.user, 2, "transport.pause");
    s.succeeds (*s.user, 3, "project.get");
    s.succeeds (*s.user, 4, "track.create", {{"kind", "midi"}});
    CHECK (s.responses (*s.agent).empty());
    s.detected = true;
    REQUIRE (pumpUntil ([&] { return s.responses (*s.agent).size() == 1; }));
    CHECK (s.responses (*s.agent)[0]["result"]["bpm"] == 77.0);

    s.detected = false;
    s.send (*s.agent, 2, "analysis.detectTempo", {{"filePath", s.path ("other.wav")}});
    REQUIRE (pumpUntil ([&] { return s.detections == 2; }));
    jobs.release();
    s.succeeds (*s.user, 5, "project.render", {{"path", s.path ("out.wav")}}); // does not wait for the detection
    CHECK (s.responses (*s.agent).size() == 1);
    s.detected = true;
    REQUIRE (pumpUntil ([&] { return s.responses (*s.agent).size() == 2; }));
    CHECK (s.responses (*s.agent)[1].contains ("result"));
}

TEST_CASE ("T-213 AC1 a detection in the file of a render waits for the file, then its time for the tempo begins",
           "[rpc][server][tempo][render]")
{
    DetectingServer s;
    s.cache().setWaitLimitSeconds (2.0);
    s.start();
    vibe::test::WaitingJobs jobs (s.dispatcher.backgroundJobs(), 1); // keeps the render waiting
    s.send (*s.agent, 1, "project.render", {{"path", s.path ("out.wav")}});
    s.send (*s.agent, 2, "analysis.detectTempo", {{"filePath", s.path ("out.wav")}});
    pumpUntil ([] { return false; }, std::chrono::milliseconds (2500)); // longer than the limit
    CHECK (s.detections == 0);
    CHECK (s.responses (*s.agent).empty());
    s.succeeds (*s.agent, 3, "project.get"); // passes the waiting detection, which changes nothing

    jobs.release();
    REQUIRE (pumpUntil ([&] { return s.detections == 1; }));
    s.detected = true;
    REQUIRE (pumpUntil ([&] { return s.responses (*s.agent).size() == 3; }));
    for (const auto& response : s.responses (*s.agent))
    {
        INFO (response.dump());
        CHECK (response.contains ("result"));
    }
}

TEST_CASE ("T-133 a tempo that takes too long fails, and is there for the next try", "[rpc][server][tempo]")
{
    DetectingServer s;
    s.cache().setWaitLimitSeconds (0.3);
    s.start();
    const json byPath{{"filePath", s.path ("sine.wav")}};
    s.send (*s.agent, 1, "analysis.detectTempo", byPath);
    REQUIRE (pumpUntil ([&] { return s.responses (*s.agent).size() == 1; }));
    CHECK (s.errorCode (s.responses (*s.agent).front()) == "still_detecting");
    s.detected = true;
    s.succeeds (*s.agent, 2, "analysis.detectTempo", byPath);
    CHECK (s.detections == 1);
}

TEST_CASE ("T-133 a waiting detection of a clip fails when the project is replaced, that of a file goes on",
           "[rpc][server][tempo]")
{
    DetectingServer s;
    s.start();
    const bool byClip = GENERATE (true, false);
    s.send (*s.agent, 1, "analysis.detectTempo",
            byClip ? json{{"clipId", s.clip}} : json{{"filePath", s.path ("sine.wav")}});
    REQUIRE (pumpUntil ([&] { return s.detections == 1; }));
    s.succeeds (*s.user, 1, "project.new");
    if (!byClip)
    {
        pumpUntil ([] { return false; }, std::chrono::milliseconds (150));
        CHECK (s.responses (*s.agent).empty());
        s.detected = true;
    }
    REQUIRE (pumpUntil ([&] { return s.responses (*s.agent).size() == 1; }));
    CHECK (s.errorCode (s.responses (*s.agent).front()) == (byClip ? "project_changed" : "none"));
}

namespace
{
json resultRef (int command, const char* path)
{
    return {{"$result", command}, {"path", path}};
}

json batchEntry (const char* method, const json& params)
{
    return {{"method", method}, {"params", params}};
}

/** T-212: a batch whose last command warps a clip that only a reference names. */
json warpByReference (DetectingServer& s, const std::string& kind)
{
    const auto warp = [] (int command, const char* path, const json& enabled = true)
    { return batchEntry ("clip.setWarp", {{"clipId", resultRef (command, path)}, {"enabled", enabled}}); };
    const auto duplicate = batchEntry ("clip.duplicate", {{"clipId", s.clip}, {"start", 200}});
    const auto import =
        batchEntry ("clip.importAudio", {{"trackId", s.track}, {"filePath", s.path ("new.wav")}, {"start", 100}});
    if (kind == "copy of a copy")
        return json::array ({duplicate,
                             batchEntry ("clip.duplicate", {{"clipId", resultRef (0, "clip.id")}, {"start", 300}}),
                             warp (1, "clip.id")});
    if (kind == "import")
        return json::array ({import, warp (0, "clip.id")});
    if (kind == "track")
        return json::array (
            {batchEntry ("track.duplicate", {{"trackIds", {s.track}}}), warp (0, "tracks[0].clips[0].id")});
    // `muted` is true after the first command.
    return json::array ({batchEntry ("clip.update", {{"clipId", s.clip}, {"muted", true}}),
                         warp (0, "clip.id", resultRef (0, "clip.muted"))});
}
} // namespace

TEST_CASE ("T-212 AC3 a batch waits for the tempo of a clip named by reference and does not hold up others",
           "[rpc][server][tempo][references]")
{
    DetectingServer s;
    REQUIRE (vibe::test::writeWav (s.file ("new.wav"), vibe::test::sineBuffer (0.5, 300.0, 48000.0, 1), 48000.0, 24));
    s.start();
    const std::string kind = GENERATE ("copy of a copy", "import", "track", "enabled by reference");
    CAPTURE (kind);
    s.send (*s.agent, 1, "edit.batch", {{"commands", warpByReference (s, kind)}});
    REQUIRE (pumpUntil ([&] { return s.detections == 1; }));
    s.succeeds (*s.user, 1, "transport.setTempo", {{"tempoBpm", 100}});
    CHECK (s.responses (*s.agent).empty());

    s.detected = true;
    REQUIRE (pumpUntil ([&] { return s.responses (*s.agent).size() == 1; }));
    const auto response = s.responses (*s.agent).front();
    INFO (response.dump());
    REQUIRE (response.contains ("result"));
    CHECK (response["result"]["results"].back()["clip"]["warp"]["sourceBpm"] == 77.0);
    CHECK (s.detections == 1);
}

TEST_CASE ("T-212 AC3 a batch with references is not run in another project", "[rpc][server][tempo][references]")
{
    DetectingServer s;
    s.start();
    s.send (*s.agent, 1, "edit.batch", {{"commands", warpByReference (s, "copy of a copy")}});
    REQUIRE (pumpUntil ([&] { return s.detections == 1; }));
    s.succeeds (*s.user, 1, "project.new");
    REQUIRE (pumpUntil ([&] { return s.responses (*s.agent).size() == 1; }));
    CHECK (s.errorCode (s.responses (*s.agent).front()) == "project_changed");
    CHECK (s.run ("project.get")["tracks"].empty());
}

TEST_CASE ("T-212 AC3 a read-only client starts nothing with a batch with references",
           "[rpc][server][tempo][access][references]")
{
    DetectingServer s;
    s.start();
    Client reader (s.server->port(), "/?access=read");
    REQUIRE (pumpUntil ([&] { return reader.open.load(); }));
    s.send (reader, 1, "edit.batch", {{"commands", warpByReference (s, "copy of a copy")}});
    REQUIRE (pumpUntil ([&] { return s.responses (reader).size() == 1; }));
    CHECK (s.errorCode (s.responses (reader).front()) == "permission_denied");
    CHECK (s.detections == 0);
}

TEST_CASE ("T-212 a long chain of references cannot overflow the stack or hold up the engine",
           "[rpc][server][tempo][references]")
{
    DetectingServer s;
    s.detected = true;
    s.start();
    const auto warp = [] (int command)
    { return batchEntry ("clip.setWarp", {{"clipId", resultRef (command, "clip.id")}, {"enabled", true}}); };

    SECTION ("a batch that is far too long is refused before anything is followed")
    {
        const int count = 90000; // the request stays below the limit of 4 MiB
        std::vector<json> commands{{{"params", {{"clipId", s.clip}}}}};
        for (int i = 0; i < count; ++i)
            commands.push_back ({{"params", {{"clipId", {{"$result", i}}}}}});
        commands.push_back (warp (count));
        s.send (*s.agent, 1, "edit.batch", {{"commands", commands}});
        REQUIRE (pumpUntil ([&] { return s.responses (*s.agent).size() == 1; }));
        CHECK (s.errorCode (s.responses (*s.agent).front()) == "invalid_params"); // no method
        CHECK (s.detections == 0);
    }
    SECTION ("the longest chain that is allowed works, with many ways into it")
    {
        // 128 copies, each of the one before, and 128 commands that warp one of them.
        auto commands = json::array ({batchEntry ("clip.duplicate", {{"clipId", s.clip}, {"start", 200}})});
        for (int i = 1; i < 128; ++i)
            commands.push_back (
                batchEntry ("clip.duplicate", {{"clipId", resultRef (i - 1, "clip.id")}, {"start", 200 + 100 * i}}));
        for (int i = 127; i >= 0; --i)
            commands.push_back (warp (i));
        REQUIRE (commands.size() == 256);
        s.send (*s.agent, 1, "edit.batch", {{"commands", commands}});
        REQUIRE (pumpUntil ([&] { return s.responses (*s.agent).size() == 1; }, std::chrono::seconds (60)));
        const auto response = s.responses (*s.agent).front();
        INFO (response.dump().substr (0, 1000));
        REQUIRE (response.contains ("result"));
        for (std::size_t i = 128; i < 256; ++i)
            CHECK (response["result"]["results"][i]["clip"]["warp"]["sourceBpm"] == 77.0);
        CHECK (s.detections == 1);
    }
}

TEST_CASE ("T-133 a batch may warp clips of many files, and of missing ones", "[rpc][server][tempo]")
{
    DetectingServer s;
    s.detected = true;
    const int count = 80; // more than are kept for later requests
    auto commands = json::array();
    std::vector<std::string> clips;
    for (int i = 0; i < count; ++i)
    {
        const auto name = "loop" + std::to_string (i) + ".wav";
        REQUIRE (vibe::test::writeWav (s.file (name.c_str()), vibe::test::sineBuffer (0.5, 200.0 + i, 48000.0, 1),
                                       48000.0, 24));
        clips.push_back (s.run ("clip.importAudio",
                                {{"trackId", s.track}, {"filePath", s.path (name.c_str())}, {"start", 10 + 10 * i}})
                             .at ("clip")
                             .at ("id")
                             .get<std::string>());
        commands.push_back ({{"method", "clip.setWarp"}, {"params", {{"clipId", clips.back()}, {"enabled", true}}}});
    }

    SECTION ("80 files")
    {
        s.start();
        s.succeeds (*s.agent, 1, "edit.batch", {{"commands", commands}});
        CHECK (s.detections == count);
        const auto project = s.run ("project.get"); // named: the loop would not keep it alive
        for (const auto& clip : project["tracks"][0]["clips"])
            if (clip["id"] != s.clip)
                CHECK (clip["warp"]["sourceBpm"] == 77.0);
    }
    SECTION ("two clips of one missing file")
    {
        s.dispatcher.context().tempoDetections().setDetectFunctionForTests (
            [shared = s.control] (const juce::File& file, const std::atomic<bool>& cancel)
            {
                ++shared->detections;
                return vibe::model::detectFileTempo (file, cancel);
            });
        const auto copy = s.run ("clip.duplicate", {{"clipId", clips[0]}, {"start", 5}}).at ("clip").at ("id");
        auto* const clip = vibe::model::findAudioClip (s.dispatcher.context().project()->edit(), clips[0]);
        REQUIRE (clip != nullptr);
        REQUIRE (clip->getOriginalFile().deleteFile());
        s.start();
        const json two{{{"method", "clip.setWarp"}, {"params", {{"clipId", clips[0]}, {"enabled", true}}}},
                       {{"method", "clip.setWarp"}, {"params", {{"clipId", copy}, {"enabled", true}}}}};
        s.succeeds (*s.agent, 1, "edit.batch", {{"commands", two}});
        CHECK (s.detections == 1);
        const auto project = s.run ("project.get"); // named: the loop would not keep it alive
        for (const auto& found : project["tracks"][0]["clips"])
            if (found["id"] == clips[0] || found["id"] == copy)
                CHECK (found["warp"]["sourceBpm"] == 90.0); // the project's
        // A new request tries again.
        s.succeeds (*s.agent, 2, "edit.undo");
        s.succeeds (*s.agent, 3, "clip.setWarp", {{"clipId", copy}, {"enabled", true}});
        CHECK (s.detections == 2);
    }
}

TEST_CASE ("T-133 a read-only client can detect a tempo but starts nothing with a refused command",
           "[rpc][server][tempo][access]")
{
    DetectingServer s;
    s.start();
    Client reader (s.server->port(), "/?access=read");
    REQUIRE (pumpUntil ([&] { return reader.open.load(); }));
    s.send (reader, 1, "clip.setWarp", {{"clipId", s.clip}, {"enabled", true}});
    REQUIRE (pumpUntil ([&] { return s.responses (reader).size() == 1; }));
    CHECK (s.errorCode (s.responses (reader).front()) == "permission_denied");
    CHECK (s.detections == 0);
    s.detected = true;
    s.succeeds (reader, 2, "analysis.detectTempo", {{"clipId", s.clip}});
}

namespace
{
/** T-132 with T-127: a sounding synth with an EQ beside the warped clip; both clients can watch it. */
struct WatchedServer : WarpedServer
{
    std::string synth, eq;

    WatchedServer()
        : WarpedServer (vibe::AudioDeviceMode::nullRealtime)
    {
        synth = run ("track.create", {{"kind", "midi"}}).at ("track").at ("id").get<std::string>();
        run ("device.addInstrument", {{"trackId", synth}});
        eq = run ("device.addEffect", {{"trackId", synth}, {"pluginId", "eq"}})
                 .at ("device")
                 .at ("id")
                 .get<std::string>();
        start();
        resultOf (*user, 101, "track.noteOn", {{"trackId", synth}, {"pitch", 69}});
        resultOf (*user, 102, "live.watch", {{"trackId", synth}});
        resultOf (*agent, 101, "live.watch", {{"deviceId", eq}});
        REQUIRE (hearsMore (*user, "trackId", synth));
        REQUIRE (hearsMore (*agent, "deviceId", eq));
    }

    /** Whether the client gets more live.data with signal about the target from now on. */
    static bool hearsMore (const Client& client, const char* kind, const std::string& id)
    {
        const auto count = [&]
        {
            std::size_t found = 0;
            for (const auto& data : notificationsOf (client, "live.data"))
                if (data.value (kind, std::string()) == id && data.at ("output").at ("peakDb") > -40.0)
                    ++found;
            return found;
        };
        const auto before = count();
        return pumpUntil ([&] { return count() >= before + 3; });
    }

    vibe::model::LiveWatches& watches() { return dispatcher.context().project()->liveWatches(); }
};
} // namespace

TEST_CASE ("T-132 live data flows to every client while a render waits, and watches behind it keep their place",
           "[rpc][server][clip-warp][live][realtime]")
{
    WatchedServer s;
    s.send (*s.agent, 1, "project.render", {{"path", s.path ("out.wav")}});
    s.send (*s.agent, 2, "live.watch", {{"trackId", s.synth}});
    s.send (*s.agent, 3, "live.unwatch", {{"deviceId", s.eq}});
    pumpUntil ([] { return false; }, std::chrono::milliseconds (200));
    CHECK (s.hearsMore (*s.agent, "deviceId", s.eq));
    CHECK (s.hearsMore (*s.user, "trackId", s.synth));

    // The other client's own requests about live data run at once.
    CHECK (resultOf (*s.user, 110, "live.unwatch", {{"trackId", s.synth}}) == json{{"stopped", true}});
    resultOf (*s.user, 111, "live.watch", {{"deviceId", s.eq}});
    CHECK (s.hearsMore (*s.user, "deviceId", s.eq));
    CHECK (resultOf (*s.user, 112, "live.getData", {{"deviceId", s.eq}}).at ("output").at ("peakDb") > -40.0);

    CHECK (s.responses (*s.agent).size() == 1); // that of the live.watch before the render
    for (const auto& data : notificationsOf (*s.agent, "live.data"))
        CHECK (data.contains ("deviceId"));
    CHECK_FALSE (s.file ("out.wav").exists());

    s.released = true;
    REQUIRE (pumpUntil ([&] { return s.responses (*s.agent).size() == 4; }));
    const auto responses = withRenderFirst (s.responses (*s.agent), 1);
    for (std::size_t i = 1; i < responses.size(); ++i)
    {
        INFO (responses[i].dump());
        CHECK (responses[i].at ("id") == static_cast<int> (i));
        REQUIRE (responses[i].contains ("result"));
    }
    CHECK (responses[3].at ("result") == json{{"stopped", true}});

    // The streams go on after the render, now with the new watches.
    resultOf (*s.user, 113, "track.noteOn", {{"trackId", s.synth}, {"pitch", 69}});
    CHECK (s.hearsMore (*s.agent, "trackId", s.synth));
    CHECK (s.hearsMore (*s.user, "deviceId", s.eq));
}

TEST_CASE ("T-132 a client that disconnects while its render waits leaves no live watches",
           "[rpc][server][clip-warp][live][realtime]")
{
    WatchedServer s;
    const auto eqTap = vibe::deviceTaps (s.testEngine.engine())
                           ->tapFor (s.dispatcher.context().project()->edit(),
                                     tracktion::EditItemID::fromString (juce::String (s.eq)));
    REQUIRE (eqTap->isActive());
    s.send (*s.agent, 1, "project.render", {{"path", s.path ("out.wav")}});
    s.send (*s.agent, 2, "live.watch", {{"deviceId", s.eq}});
    pumpUntil ([] { return false; }, std::chrono::milliseconds (200));
    REQUIRE (s.responses (*s.agent).size() == 1);

    s.agent.reset();
    REQUIRE (pumpUntil ([&] { return !eqTap->isActive(); })); // now, not when the render has run
    CHECK_FALSE (s.file ("out.wav").exists());
    CHECK (s.hearsMore (*s.user, "trackId", s.synth));

    // The waiting live.watch runs after the render, for a client that is gone: it ends right away.
    s.released = true;
    REQUIRE (pumpUntil ([&] { return s.file ("out.wav").existsAsFile(); }));
    resultOf (*s.user, 110, "transport.get");
    CHECK (pumpUntil ([&] { return !eqTap->isActive(); }));
    CHECK_FALSE (s.watches().empty());
    CHECK (resultOf (*s.user, 111, "live.unwatch", {{"trackId", s.synth}}) == json{{"stopped", true}});
    CHECK (s.watches().empty());
}

TEST_CASE ("T-132 a live.watch behind a waiting render is not for a project that another client opened",
           "[rpc][server][clip-warp][live][realtime]")
{
    WatchedServer s;
    s.run ("project.save", {{"path", s.path ("other.vibe")}});
    s.send (*s.agent, 1, "project.render", {{"path", s.path ("out.wav")}});
    s.send (*s.agent, 2, "live.watch", {{"trackId", s.synth}});
    pumpUntil ([] { return false; }, std::chrono::milliseconds (200));
    REQUIRE (s.responses (*s.agent).size() == 1);
    resultOf (*s.user, 110, "project.open", {{"path", s.path ("other.vibe")}}); // has a track with the same id

    REQUIRE (pumpUntil ([&] { return s.responses (*s.agent).size() == 3; }));
    CHECK (s.errorCode (s.responses (*s.agent)[1]) == "project_changed");
    CHECK (s.errorCode (s.responses (*s.agent)[2]) == "project_changed");
    CHECK (pumpUntil ([&] { return notificationsOf (*s.agent, "live.ended").size() == 1; }));
    CHECK (notificationsOf (*s.agent, "live.ended") == std::vector<json>{{{"deviceId", s.eq}}});
    CHECK (s.watches().empty());
}

TEST_CASE ("T-149 AC1 a preview stops when its client disconnects, not when another one does; every client is told",
           "[rpc][server][preview][realtime]")
{
    vibe::test::TestEngine testEngine (vibe::AudioDeviceMode::nullRealtime);
    ix::initNetSystem();
    CommandDispatcher dispatcher (testEngine.engine());
    vibe::rpc::RpcServer server (dispatcher, vibe::rpc::RpcServerOptions{0});
    REQUIRE_FALSE (server.start().has_value());
    const auto file = testEngine.tempDir().file ("tone.wav");
    REQUIRE (vibe::test::writeSineWav (file, 30.0));
    const json tone{{"filePath", file.getFullPathName().toStdString()}};

    auto browser = std::make_unique<Client> (server.port(), "/?access=read");
    auto other = std::make_unique<Client> (server.port());
    Client watcher (server.port());
    REQUIRE (pumpUntil ([&] { return browser->open && other->open && watcher.open; }));
    const auto endings = [&] { return notificationsOf (watcher, "samples.previewEnded"); };

    // Only files of the sample folders for a read-only client.
    browser->send (json{{"jsonrpc", "2.0"}, {"id", 1}, {"method", "samples.startPreview"}, {"params", tone}});
    REQUIRE (pumpUntil ([&] { return browser->messages().size() == 1; }));
    CHECK (browser->messages().front().at ("error").at ("data").at ("code") == "permission_denied");
    resultOf (*other, 1, "samples.addFolder", {{"path", testEngine.tempDir().path().getFullPathName().toStdString()}});

    const auto first = resultOf (*browser, 2, "samples.startPreview", tone).at ("previewId");
    other.reset();
    pumpUntil ([] { return false; }, std::chrono::milliseconds (300));
    CHECK (endings().empty());
    CHECK (resultOf (watcher, 3, "samples.getPreview").at ("preview").at ("previewId") == first);

    // A start behind the preview's own stop keeps its order.
    browser->send (json{{"jsonrpc", "2.0"}, {"id", 4}, {"method", "samples.startPreview"}, {"params", tone}});
    browser->send (json{{"jsonrpc", "2.0"}, {"id", 5}, {"method", "samples.stopPreview"}});
    REQUIRE (pumpUntil ([&] { return endings().size() == 2; }));
    CHECK (endings()[0] == json{{"previewId", first}, {"reason", "replaced"}});
    CHECK (endings()[1].at ("reason") == "stopped");

    const auto last = resultOf (*browser, 6, "samples.startPreview", tone).at ("previewId");
    browser.reset();
    REQUIRE (pumpUntil ([&] { return endings().size() == 3; }));
    CHECK (endings()[2] == json{{"previewId", last}, {"reason", "stopped"}});
    CHECK_FALSE (resultOf (watcher, 7, "samples.getPreview").contains ("preview"));
}

namespace
{
/** T-149: two clients of an engine with a (silent) realtime device, and files to preview. */
struct PreviewClients
{
    PreviewClients()
    {
        ix::initNetSystem();
        REQUIRE_FALSE (server.start().has_value());
        REQUIRE (vibe::test::writeSineWav (testEngine.tempDir().file ("tone.wav"), 30.0));
        browser = std::make_unique<Client> (server.port());
        other = std::make_unique<Client> (server.port());
        REQUIRE (pumpUntil ([&] { return browser->open && other->open; }));
    }

    [[nodiscard]] json file (const char* name)
    {
        return {{"filePath", testEngine.tempDir().file (name).getFullPathName().toStdString()}};
    }

    static void send (Client& client, int id, const char* method, const json& params = json::object())
    {
        client.send (json{{"jsonrpc", "2.0"}, {"id", id}, {"method", method}, {"params", params}});
    }

    /** The ids of the answers so far, in their order. */
    static std::vector<int> answered (const Client& client)
    {
        std::vector<int> ids;
        for (const auto& message : client.messages())
            if (message.contains ("id"))
                ids.push_back (message.at ("id").get<int>());
        return ids;
    }

    static json answer (const Client& client, int id)
    {
        for (const auto& message : client.messages())
            if (message.value ("id", 0) == id)
                return message;
        return {};
    }

    [[nodiscard]] bool isPlaying() { return dispatcher.context().previewPlayer().current().has_value(); }

    vibe::test::TestEngine testEngine{vibe::AudioDeviceMode::nullRealtime};
    CommandDispatcher dispatcher{testEngine.engine()};
    vibe::rpc::RpcServer server{dispatcher, vibe::rpc::RpcServerOptions{0}};
    std::unique_ptr<Client> browser, other;
};
} // namespace

TEST_CASE ("T-149 AC1 neither a stop nor the changes of others wait for a long samples.getPeaks",
           "[rpc][server][preview][realtime]")
{
    PreviewClients s;
    // An hour of silence at 8 kHz: a header, and zeros that take no place on most disks.
    const auto hour = s.testEngine.tempDir().file ("hour.wav");
    constexpr std::uint32_t bytes = 3600u * 8000u * 2u;
    {
        juce::FileOutputStream out (hour);
        REQUIRE (out.openedOk());
        out.write ("RIFF", 4);
        out.writeInt (static_cast<int> (bytes + 36u));
        out.write ("WAVEfmt ", 8);
        out.writeInt (16);
        out.writeShort (1); // PCM
        out.writeShort (1); // channels
        out.writeInt (8000);
        out.writeInt (16000);
        out.writeShort (2);
        out.writeShort (16);
        out.write ("data", 4);
        out.writeInt (static_cast<int> (bytes));
    }
    std::filesystem::resize_file (hour.getFullPathName().toStdString(), bytes + 44u);

    resultOf (*s.browser, 1, "samples.startPreview", s.file ("tone.wav"));
    auto peaks = s.file ("hour.wav");
    s.send (*s.browser, 2, "samples.getPeaks", peaks);
    s.send (*s.other, 2, "samples.getPeaks", peaks);
    s.send (*s.browser, 3, "samples.stopPreview");
    s.send (*s.other, 3, "project.new");
    s.send (*s.other, 4, "track.create", {{"kind", "audio"}});
    REQUIRE (pumpUntil ([&] { return s.answered (*s.browser).size() == 3 && s.answered (*s.other).size() == 3; },
                        std::chrono::seconds (30)));
    CHECK (s.answered (*s.browser) == std::vector<int>{1, 3, 2});
    CHECK (s.answered (*s.other) == std::vector<int>{3, 4, 2});
    CHECK (s.answer (*s.browser, 3).at ("result").at ("stopped") == true);
    CHECK (s.answer (*s.other, 4).contains ("result"));
    for (const auto& client : {std::cref (*s.browser), std::cref (*s.other)})
        CHECK (s.answer (client, 2).at ("result").at ("lengthSeconds") == 3600.0);
}

TEST_CASE ("T-149 AC1 a stop is served during a long command, and keeps its meaning behind a start that waits",
           "[rpc][server][preview][realtime]")
{
    PreviewClients s;
    std::atomic<bool> goOn{true};
    REQUIRE (s.dispatcher.registerCustomCommand (CommandSpec{"test.long", false, ProjectRequirement::none, false},
                                                 [&goOn] (vibe::commands::CommandContext& context, const json&)
                                                 {
                                                     while (goOn && context.letOthersRun())
                                                         std::this_thread::sleep_for (std::chrono::milliseconds (1));
                                                     return json::object();
                                                 }));
    const auto tone = s.file ("tone.wav");
    resultOf (*s.browser, 1, "samples.startPreview", tone);

    // The long command runs until this thread, which is inside it then, has seen the answers.
    const auto during = [&] (const std::function<bool()>& answers)
    {
        goOn = true;
        std::atomic<bool> inTime{false};
        std::thread watch (
            [&]
            {
                inTime = waitUntil (answers);
                goOn = false;
            });
        s.send (*s.other, 9, "test.long");
        const auto count = s.answered (*s.other).size();
        const bool ended = pumpUntil ([&] { return s.answered (*s.other).size() > count; }, std::chrono::seconds (15));
        watch.join();
        return ended && inTime;
    };
    std::atomic<bool> sent{false};
    CHECK (during (
        [&]
        {
            if (!sent.exchange (true))
            {
                std::this_thread::sleep_for (std::chrono::milliseconds (100)); // the long command has begun
                s.send (*s.browser, 2, "samples.stopPreview");
            }
            return s.answered (*s.browser).size() == 2;
        }));
    CHECK (s.answer (*s.browser, 2).at ("result").at ("stopped") == true);
    CHECK_FALSE (s.isPlaying());

    // One plays, another start waits for the long command, and a stop follows: silence now, and at the end.
    const auto playing = resultOf (*s.browser, 3, "samples.startPreview", tone).at ("previewId");
    sent = false;
    CHECK (during (
        [&]
        {
            if (!sent.exchange (true))
            {
                std::this_thread::sleep_for (std::chrono::milliseconds (100));
                s.send (*s.browser, 4, "samples.startPreview", tone);
                s.send (*s.browser, 5, "samples.stopPreview");
            }
            return s.answered (*s.browser).size() == 4;
        }));
    REQUIRE (pumpUntil ([&] { return s.answered (*s.browser).size() == 5; }));
    CHECK (s.answered (*s.browser) == std::vector<int>{1, 2, 3, 5, 4});
    CHECK (s.answer (*s.browser, 5).at ("result").at ("stopped") == true);
    const auto second = s.answer (*s.browser, 4).at ("result").at ("previewId");
    REQUIRE (pumpUntil ([&] { return notificationsOf (*s.browser, "samples.previewEnded").size() == 3; }));
    const auto endings = notificationsOf (*s.browser, "samples.previewEnded");
    CHECK (endings[1] == json{{"previewId", playing}, {"reason", "stopped"}});
    CHECK (endings[2] == json{{"previewId", second}, {"reason", "stopped"}});
    CHECK_FALSE (s.isPlaying());

    // A stop of a certain preview, sent before the next start is answered, does not end that one.
    const auto third = resultOf (*s.browser, 6, "samples.startPreview", tone).at ("previewId");
    sent = false;
    CHECK (during (
        [&]
        {
            if (!sent.exchange (true))
            {
                std::this_thread::sleep_for (std::chrono::milliseconds (100));
                s.send (*s.browser, 7, "samples.startPreview", tone);
                s.send (*s.browser, 8, "samples.stopPreview", {{"previewId", third}});
            }
            return s.answered (*s.browser).size() == 7;
        }));
    REQUIRE (pumpUntil ([&] { return s.answered (*s.browser).size() == 8; }));
    pumpUntil ([] { return false; }, std::chrono::milliseconds (100));
    CHECK (s.isPlaying());
}

TEST_CASE ("T-149 AC1 a stop does not wait for the file that its client's next start waits for",
           "[rpc][server][preview][realtime]")
{
    PreviewClients s;
    const auto tone = s.file ("tone.wav");
    resultOf (*s.browser, 1, "project.new");
    resultOf (*s.browser, 2, "samples.startPreview", tone);
    vibe::test::WaitingJobs before (s.dispatcher.backgroundJobs(), 1); // keeps the render waiting
    auto render = s.file ("render.wav");
    s.send (*s.browser, 3, "project.render", {{"path", render.at ("filePath")}, {"start", 0}, {"end", 1}});
    s.send (*s.browser, 4, "samples.startPreview", render);
    s.send (*s.browser, 5, "samples.stopPreview");
    REQUIRE (pumpUntil ([&] { return s.answered (*s.browser).size() == 3; }));
    CHECK (s.answered (*s.browser) == std::vector<int>{1, 2, 5});
    CHECK_FALSE (s.isPlaying());
    before.release();
    REQUIRE (pumpUntil ([&] { return s.answered (*s.browser).size() == 5; }));
    CHECK (s.answer (*s.browser, 4).contains ("result"));
    CHECK (pumpUntil ([&] { return !s.isPlaying(); }, std::chrono::milliseconds (500))); // the file has 1 s
}
