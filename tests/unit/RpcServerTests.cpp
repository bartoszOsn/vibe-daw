// T-007: in-process RpcServer tests with an IXWebSocket client (threading and serialization of commands).

// IXWebSocket first: on Windows it includes winsock2.h, which must precede windows.h.
#include <ixwebsocket/IXNetSystem.h>
#include <ixwebsocket/IXWebSocket.h>

#include "support/TestEngine.h"
#include "vibe/audio/LevelMeter.h"
#include "vibe/audio/SignalTap.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/LiveNotes.h"
#include "vibe/model/LiveWatches.h"
#include "vibe/rpc/RpcServer.h"

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <chrono>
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
