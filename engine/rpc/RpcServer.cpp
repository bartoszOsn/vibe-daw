#include "vibe/rpc/RpcServer.h"

#include "WebSocketTransport.h"
#include "vibe/model/ClipWarp.h"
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
    startTimer (std::max (1, options.meterIntervalMilliseconds));
    return std::nullopt;
}

void RpcServer::stop()
{
    JUCE_ASSERT_MESSAGE_THREAD;

    stopTimer();
    // Joins the network threads first, so nothing is enqueued afterwards.
    if (transport != nullptr)
        dispatcher.context().setRpcPort (0);
    transport.reset();
    cancelPendingUpdate();
    waitingSince.clear();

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

void RpcServer::handleAsyncUpdate()
{
    processQueue();
}

void RpcServer::timerCallback()
{
    JUCE_ASSERT_MESSAGE_THREAD;

    // Inside a running command (nested dispatch loop of an offline render) the project may be mid-change.
    if (transport == nullptr || processing)
        return;

    // T-101: abandoned gestures (no call for a while) are closed.
    if (dispatcher.context().gestures().size() > 0)
        broadcastClosedGestures (dispatcher.closeIdleGestures (
            std::chrono::steady_clock::now(), std::chrono::milliseconds (options.gestureIdleTimeoutMilliseconds)));

    // T-073: a take Tracktion ended on its own, or a recording that could not start (one project.changed each).
    broadcastEngineChanges (dispatcher.takeEngineChanges());

    if (!waitingSince.empty())
    {
        processQueue(); // T-132
        if (transport == nullptr)
            return;
    }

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

bool RpcServer::shouldHold (const PendingRequest& request)
{
    auto* const project = dispatcher.context().project();
    if (project == nullptr || project->warpedAudio() == nullptr || !project->warpedAudio()->lacksCopies())
        return false;

    const auto now = std::chrono::steady_clock::now();
    const auto [since, first] = waitingSince.try_emplace (request.client, now);
    // After the limit the command runs anyway, and fails if the audio still needs longer.
    const std::chrono::duration<double> waited = now - since->second;
    if (!request.disconnected && waited.count() < model::StretchedAudioCache::defaultWaitLimitSeconds)
    {
        const auto message = nlohmann::json::parse (request.message, nullptr, /*allow_exceptions*/ false);
        if (message.is_object() && message.contains ("method") && message["method"].is_string())
        {
            const auto params = message.value ("params", nlohmann::json::object());
            if (params.is_object() &&
                dispatcher.shouldWaitForStretching (message["method"].get<std::string>(), params, first))
                return true;
        }
    }
    return false;
}

std::optional<RpcServer::PendingRequest> RpcServer::takeNextRequest (std::set<std::uint64_t>& held)
{
    for (std::size_t index = 0;; ++index)
    {
        const PendingRequest* candidate = nullptr;
        {
            const std::lock_guard lock (queueMutex);
            if (index >= queue.size())
                return std::nullopt;
            candidate = &queue[index];
        }
        // Network threads only append, which keeps references to the elements of a deque valid.
        if (held.count (candidate->client) > 0)
            continue;
        if (shouldHold (*candidate))
        {
            held.insert (candidate->client);
            continue;
        }
        waitingSince.erase (candidate->client);

        const std::lock_guard lock (queueMutex);
        const auto position = queue.begin() + static_cast<std::ptrdiff_t> (index);
        auto request = std::move (*position);
        queue.erase (position);
        if (const auto totals = pendingTotals.find (request.client);
            !request.disconnected && totals != pendingTotals.end())
        {
            totals->second.bytes -= request.message.size();
            if (--totals->second.count == 0)
                pendingTotals.erase (totals);
        }
        return request;
    }
}

void RpcServer::processQueue()
{
    JUCE_ASSERT_MESSAGE_THREAD;

    // Re-entered from a nested dispatch loop (a command such as an offline render is still running):
    // leave the queue alone; the outer call continues with it once that command has finished.
    if (processing)
        return;

    processing = true;
    std::set<std::uint64_t> held;

    for (;;)
    {
        auto request = takeNextRequest (held);
        if (!request)
            break;

        if (request->disconnected)
        {
            broadcastClosedGestures (dispatcher.closeGesturesOf (request->client));
            if (transport == nullptr)
                break;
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
    }

    processing = false;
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
