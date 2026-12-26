#pragma once

// T-207, T-213: an engine that plays in real time, with an RPC server and two clients (the agent and the user), for
// tests of what others notice of a long command.

#include "support/AudioFixtures.h"
#include "support/TestEngine.h"
#include "vibe/EngineHost.h"
#include "vibe/audio/NullAudioDevice.h"
#include "vibe/audio/TestDevices.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/Project.h"
#include "vibe/rpc/RpcServer.h"

#include <catch2/catch_test_macros.hpp>
#include <ixwebsocket/IXNetSystem.h>
#include <ixwebsocket/IXWebSocket.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace vibe::test
{
using nlohmann::json;
using Clock = std::chrono::steady_clock;

inline constexpr double sampleRate = 48000.0;
inline constexpr double sineFrequency = 440.0;
inline constexpr const char* controllerPort = "KeyLab Essential 88 mk3 MCU/HUI";

/** Counts what the device plays, and keeps it on request. Audio thread: no allocation, locks or I/O. */
class Listener final : public audio::OutputTap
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

inline json entry (const std::string& method, const json& params)
{
    return json{{"method", method}, {"params", params}};
}

inline json step (int duration)
{
    return entry ("test.step", {{"milliseconds", duration}});
}

/** The engine with the test devices in real time, an RPC server and two clients: the agent and the user. */
struct Rig
{
    Rig()
        : host (options (settings))
        , dispatcher (host.engine())
        , server (dispatcher, rpc::RpcServerOptions{0})
    {
        ix::initNetSystem();
        REQUIRE (host.audioDeviceError().empty());
        REQUIRE (dispatcher.registerCustomCommand (
            commands::CommandSpec{"test.step", true, commands::ProjectRequirement::required, true},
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
                           audio::testMidiInputDeviceId (controllerPort)) != nullptr;
            }));
        pumpMessageLoop (100);
        host.engine().getDeviceManager().dispatchPendingUpdates();

        auto* const output =
            audio::asNullRealtimeDevice (host.engine().getDeviceManager().deviceManager.getCurrentAudioDevice());
        REQUIRE (output != nullptr);
        output->setOutputTap (&listener);
    }

    ~Rig()
    {
        if (auto* const output =
                audio::asNullRealtimeDevice (host.engine().getDeviceManager().deviceManager.getCurrentAudioDevice()))
            output->setOutputTap (nullptr);
        agent.reset();
        user.reset();
        server.stop();
    }

    static EngineHostOptions options (const TempDir& folder)
    {
        EngineHostOptions result;
        result.applicationName = "VibeDAWTests";
        result.settingsDirectory = folder.path();
        result.audioDevice = AudioDeviceMode::test;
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
            pumpMessageLoop (2);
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
        REQUIRE (writeSineWav (file, 30.0, sineFrequency));
        run ("clip.importAudio",
             {{"trackId", track ("audio")}, {"filePath", file.getFullPathName().toStdString()}, {"start", 0.0}});
    }

    void play()
    {
        run ("transport.play");
        REQUIRE (pumpUntil ([&] { return listener.audible.load(); }));
        pumpMessageLoop (300);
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
        std::vector<audio::TestMidiEvent> events (1);
        events[0].bytes[0] = 0x90;
        events[0].bytes[1] = note;
        events[0].bytes[2] = 0x7F;
        events[0].size = 3;
        (void)host.testDevices()->midiInput().inject (events, true, controllerPort);
    }

    juce::ScopedJuceInitialiser_GUI juceInit;
    TempDir settings;
    TempDir files;
    Listener listener;
    EngineHost host;
    commands::CommandDispatcher dispatcher;
    rpc::RpcServer server;
    std::atomic<int> steps{0};
    std::function<void (int)> onStep;
    std::optional<Client> agent;
    std::optional<Client> user;
};

/** The largest jump of the recorded sine against its own continuation; 0 for a sine without a gap. */
inline double worstBreak (const Listener& listener)
{
    const double factor = 2.0 * std::cos (2.0 * juce::MathConstants<double>::pi * sineFrequency / sampleRate);
    double worst = 0.0;
    const auto& x = listener.recorded;
    for (std::size_t i = 2; i < static_cast<std::size_t> (listener.kept.load()); ++i)
        worst = juce::jmax (worst, std::abs (static_cast<double> (x[i]) - factor * static_cast<double> (x[i - 1]) +
                                             static_cast<double> (x[i - 2])));
    return worst;
}
} // namespace vibe::test
