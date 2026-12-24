#include "vibe/rpc/RpcServer.h"

#include "WebSocketTransport.h"
#include "vibe/EngineHost.h"
#include "vibe/audio/MidiControllers.h"
#include "vibe/commands/TransportButtonCommands.h"
#include "vibe/model/Transport.h"
#include "vibe/rpc/JsonRpc.h"

#include <algorithm>
#include <chrono>

namespace vibe::rpc
{
namespace
{
constexpr const char* loopbackHost = "127.0.0.1";
/** Client id of submitLocalCommand requests; WebSocket clients are numbered from 1. */
constexpr std::uint64_t localClient = 0;
} // namespace

RpcServer::RpcServer (commands::CommandDispatcher& dispatcherToUse, RpcServerOptions optionsToUse)
    : dispatcher (dispatcherToUse)
    , options (optionsToUse)
{
    JUCE_ASSERT_MESSAGE_THREAD;
}

RpcServer::~RpcServer()
{
    JUCE_ASSERT_MESSAGE_THREAD;
    stop();
}

std::optional<std::string> RpcServer::start()
{
    JUCE_ASSERT_MESSAGE_THREAD;

    if (transport != nullptr)
        return std::string ("RPC server already started");

    auto newTransport = std::make_unique<WebSocketTransport> (
        loopbackHost, options.port, TransportLimits{options.maxIncomingMessageBytes, options.maxOutgoingQueueBytes},
        WebSocketTransport::Callbacks{[this] (ClientId client, commands::AccessLevel access, std::string message)
                                      { return enqueue (client, access, std::move (message)); },
                                      [this] (ClientId client)
                                      {
                                          // T-101: queued behind the client's own requests, so a gesture it ended is
                                          // not closed twice.
                                          {
                                              const std::lock_guard lock (queueMutex);
                                              queue.push_back (
                                                  PendingRequest{client, commands::AccessLevel::read, {}, true});
                                          }
                                          triggerAsyncUpdate();
                                      }});

    if (auto error = newTransport->start())
        return "cannot listen on " + std::string (loopbackHost) + ":" + std::to_string (options.port) + ": " + *error;

    transport = std::move (newTransport);
    dispatcher.context().setRpcPort (transport->port()); // app.getMcpInfo (T-099)
    if (auto* controllers = midiControllers (dispatcher.context().engine()))
        controllers->setButtonHandler ([this] (audio::TransportButton button) { submitTransportButton (button); });
    startTimer (std::max (1, options.meterIntervalMilliseconds));
    return std::nullopt;
}

void RpcServer::stop()
{
    JUCE_ASSERT_MESSAGE_THREAD;

    stopTimer();
    liveTimer.stopTimer();
    if (auto* project = dispatcher.context().project())
        project->liveWatches().endAll(); // T-127: no client is left to be told
    // Joins the network threads first, so nothing is enqueued afterwards.
    if (transport != nullptr)
    {
        dispatcher.context().setRpcPort (0);
        if (auto* controllers = midiControllers (dispatcher.context().engine()))
            controllers->setButtonHandler ({});
    }
    transport.reset();
    cancelPendingUpdate();

    const std::lock_guard lock (queueMutex);
    queue.clear();
    pendingTotals.clear();
}

int RpcServer::port() const noexcept
{
    return transport != nullptr ? transport->port() : 0;
}

std::size_t RpcServer::clientCount() const
{
    return transport != nullptr ? transport->clientCount() : 0;
}

bool RpcServer::enqueue (std::uint64_t client, commands::AccessLevel access, std::string message)
{
    {
        const std::lock_guard lock (queueMutex);
        auto& totals = pendingTotals[client];
        if (totals.count >= options.maxPendingRequestsPerClient ||
            totals.bytes + message.size() > options.maxPendingRequestBytesPerClient)
        {
            if (totals.count == 0)
                pendingTotals.erase (client);
            return false;
        }

        ++totals.count;
        totals.bytes += message.size();
        queue.push_back (PendingRequest{client, access, std::move (message)});
    }
    triggerAsyncUpdate();
    return true;
}

void RpcServer::submitLocalCommand (std::string_view method, const nlohmann::json& params)
{
    JUCE_ASSERT_MESSAGE_THREAD;

    // A JSON-RPC notification (no id): processQueue runs it and broadcasts project.changed, but sends no response.
    auto message = serialize (nlohmann::json{{"jsonrpc", "2.0"}, {"method", std::string (method)}, {"params", params}});
    {
        const std::lock_guard lock (queueMutex);
        queue.push_back (PendingRequest{localClient, commands::AccessLevel::full, std::move (message)});
    }
    triggerAsyncUpdate();
}

void RpcServer::submitTransportButton (audio::TransportButton button)
{
    JUCE_ASSERT_MESSAGE_THREAD;
    {
        const std::lock_guard lock (queueMutex);
        queue.push_back (PendingRequest{localClient, commands::AccessLevel::full, {}, false, button});
    }
    triggerAsyncUpdate();
}

void RpcServer::handleAsyncUpdate()
{
    processQueue();
}

void RpcServer::timerCallback()
{
    JUCE_ASSERT_MESSAGE_THREAD;

    if (transport == nullptr)
        return;
    // Inside a running command (nested dispatch loop of an offline render) the project may be mid-change, except while
    // live.getData listens: then the meters go on.
    if (processing)
    {
        if (isListening())
            sendMeters();
        return;
    }

    // T-101: abandoned gestures (no call for a while) are closed.
    if (dispatcher.context().gestures().size() > 0)
        broadcastClosedGestures (dispatcher.closeIdleGestures (
            std::chrono::steady_clock::now(), std::chrono::milliseconds (options.gestureIdleTimeoutMilliseconds)));

    // T-073: a take Tracktion ended on its own, or a recording that could not start (one project.changed each).
    broadcastEngineChanges (dispatcher.takeEngineChanges());

    updateButtonLights(); // T-190

    sendMeters();
}

void RpcServer::sendMeters()
{
    if (transport->clientCount() == 0)
        return;

    auto* project = dispatcher.context().project();
    if (project == nullptr)
        return;

    // T-073: recording progress at the same rate (also during the count-in).
    if (auto progress = makeRecordingProgressNotification (dispatcher); !progress.empty())
        transport->broadcast (std::move (progress));

    if (!model::isActuallyPlaying (project->edit()))
        return;

    if (auto notification = makeMixerMetersNotification (dispatcher); !notification.empty())
        transport->broadcast (std::move (notification));
}

void RpcServer::processQueue()
{
    JUCE_ASSERT_MESSAGE_THREAD;

    // Re-entered from a nested dispatch loop (a command such as an offline render is still running):
    // leave the queue alone; the outer call continues with it once that command has finished.
    if (processing)
        return;

    processing = true;

    for (;;)
    {
        std::optional<PendingRequest> request;
        {
            const std::lock_guard lock (queueMutex);
            if (queue.empty())
                break;
            request = std::move (queue.front());
            queue.pop_front();

            if (const auto totals = pendingTotals.find (request->client);
                !request->disconnected && totals != pendingTotals.end())
            {
                totals->second.bytes -= request->message.size();
                if (--totals->second.count == 0)
                    pendingTotals.erase (totals);
            }
        }

        if (request->disconnected)
        {
            dispatcher.releaseLiveNotesOf (request->client);   // T-125
            dispatcher.releaseLiveWatchesOf (request->client); // T-127
            broadcastClosedGestures (dispatcher.closeGesturesOf (request->client));
            if (transport == nullptr)
                break;
            updateLiveWatches();
            continue;
        }

        if (request->button)
        {
            runTransportButton (*request->button);
            if (transport == nullptr)
                break;
            updateLiveWatches();
            continue;
        }

        dispatcher.context().setCaller (request->client); // T-101: gesture ids are per client
        auto outcome = handleJsonRpcMessage (request->message, dispatcher, request->access);
        dispatcher.context().setCaller (0);

        // stop() may have been called by a command (e.g. a future shutdown command) or from a nested loop.
        if (transport == nullptr)
            break;

        if (outcome.response.has_value())
            transport->send (request->client, std::move (*outcome.response));

        if (outcome.projectChanged)
        {
            ++version;
            if (auto notification = makeProjectChangedNotification (dispatcher, outcome.method, version);
                !notification.empty())
                transport->broadcast (std::move (notification));
        }
        updateLiveWatches();
    }

    processing = false;
}

void RpcServer::updateLiveWatches()
{
    for (const auto& ended : dispatcher.context().takeEndedLiveWatches())
        if (auto notification = makeLiveEndedNotification (ended.target); !notification.empty())
            transport->send (ended.owner, std::move (notification));

    const auto* project = dispatcher.context().project();
    if (project == nullptr || project->liveWatches().empty())
        liveTimer.stopTimer();
    else if (!liveTimer.isTimerRunning())
        liveTimer.startTimer (std::max (1, options.liveDataIntervalMilliseconds));
}

bool RpcServer::isListening()
{
    const auto* project = dispatcher.context().project();
    return project != nullptr && project->liveWatches().isCapturing();
}

void RpcServer::sendLiveData()
{
    JUCE_ASSERT_MESSAGE_THREAD;

    // As in timerCallback(): not while a command's nested dispatch loop runs, except live.getData's.
    if (transport == nullptr || (processing && !isListening()))
        return;
    if (!processing)
        updateLiveWatches(); // the engine may have changed the project on its own
    auto* project = dispatcher.context().project();
    if (project == nullptr)
        return;

    project->liveWatches().update (
        model::LiveWatches::Clock::now(),
        [this] (const schema::LiveDataParams& data, const std::vector<model::LiveWatches::Owner>& receivers)
        {
            const auto message = std::make_shared<const std::string> (makeLiveDataNotification (data));
            std::vector<model::LiveWatches::Owner> missed;
            for (const auto client : receivers)
                if (message->empty() || !transport->sendIfKeepingUp (client, message))
                    missed.push_back (client);
            return missed;
        });
}

void RpcServer::runTransportButton (audio::TransportButton button)
{
    const auto command = commands::commandForTransportButton (dispatcher, button);
    if (!command)
        return;

    const auto result = dispatcher.dispatch (*command);
    if (transport == nullptr)
        return;

    std::string notification;
    if (result.ok())
        notification = makeProjectChangedNotification (dispatcher, *command, ++version);
    else
        notification = makeButtonRefusedNotification (*command, result.error());
    if (!notification.empty())
        transport->broadcast (std::move (notification));
}

void RpcServer::updateButtonLights()
{
    auto* controllers = midiControllers (dispatcher.context().engine());
    if (controllers == nullptr)
        return;
    audio::TransportLights lights;
    if (auto* project = dispatcher.context().project())
    {
        lights.playing = model::isActuallyPlaying (project->edit());
        lights.recording = project->recorder().state().active;
    }
    controllers->updateLights (lights);
}

void RpcServer::broadcastEngineChanges (const std::vector<commands::EngineChange>& changes)
{
    for (const auto& change : changes)
    {
        if (transport == nullptr)
            return;
        ++version;
        if (auto notification = makeProjectChangedNotification (dispatcher, change.cause, version, change.reason);
            !notification.empty())
            transport->broadcast (std::move (notification));
    }
}

void RpcServer::broadcastClosedGestures (const std::vector<std::string>& causes)
{
    for (const auto& cause : causes)
    {
        if (transport == nullptr)
            return;
        ++version;
        if (auto notification = makeProjectChangedNotification (dispatcher, cause, version); !notification.empty())
            transport->broadcast (std::move (notification));
    }
}
} // namespace vibe::rpc
