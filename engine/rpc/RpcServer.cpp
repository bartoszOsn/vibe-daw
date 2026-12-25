#include "vibe/rpc/RpcServer.h"

#include "WebSocketTransport.h"
#include "vibe/EngineHost.h"
#include "vibe/audio/MidiControllers.h"
#include "vibe/commands/TransportButtonCommands.h"
#include "vibe/model/ClipWarp.h"
#include "vibe/model/Transport.h"
#include "vibe/rpc/JsonRpc.h"
#include "vibe/schema/Commands.h"

#include <algorithm>
#include <chrono>
#include <utility>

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
    requestsWait = false;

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

    if (requestsWait)
    {
        processQueue(); // T-132
        if (transport == nullptr)
            return;
    }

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

void RpcServer::startWait (PendingRequest& request)
{
    if (!request.wait)
        request.wait = Wait{std::chrono::steady_clock::now(), dispatcher.context().projectGeneration()};
}

void RpcServer::expectCurrentProject (std::uint64_t client)
{
    const std::lock_guard lock (queueMutex);
    for (auto& request : queue)
        if (request.client == client && request.wait)
            request.wait->projectGeneration = dispatcher.context().projectGeneration();
}

bool RpcServer::shouldHold (PendingRequest& request)
{
    auto& context = dispatcher.context();
    auto* const project = context.project();
    if (request.disconnected || request.button)
        return false;
    const bool lacksCopies =
        project != nullptr && project->warpedAudio() != nullptr && project->warpedAudio()->lacksCopies();
    // Without reading the JSON of every request twice.
    const auto mentions = [&request] (std::string_view method)
    { return request.message.find (method) != std::string::npos; };
    const bool mayNeedTempo =
        mentions (schema::commands::AnalysisDetectTempo::name) || mentions (schema::commands::ClipSetWarp::name);
    if (!lacksCopies && !mayNeedTempo)
        return false;

    if (request.wait)
    {
        const auto* const cache = stretchedAudioCache (context.engine());
        const auto limit =
            cache != nullptr ? cache->waitLimitSeconds() : model::StretchedAudioCache::defaultWaitLimitSeconds;
        const std::chrono::duration<double> waited = std::chrono::steady_clock::now() - request.wait->since;
        if (waited.count() >= limit)
            return false; // it fails now unless its audio is ready (still_stretching) or the tempo known
    }

    const auto message = nlohmann::json::parse (request.message, nullptr, /*allow_exceptions*/ false);
    if (!message.is_object() || !message.contains ("method") || !message["method"].is_string())
        return false;
    const auto params = message.value ("params", nlohmann::json::object());
    if (!params.is_object())
        return false;
    const auto method = message["method"].get<std::string>();

    // It fails now (project_changed), unless it is only about a file.
    const bool otherProject = request.wait && request.wait->projectGeneration != context.projectGeneration();
    const bool needsProject = method != schema::commands::AnalysisDetectTempo::name || params.contains ("clipId");
    if (otherProject && needsProject)
        return false;

    const bool mayRun = request.access != commands::AccessLevel::read || !dispatcher.isMutating (method);
    if (mayNeedTempo && mayRun && dispatcher.shouldWaitForTempo (method, params))
        return true;
    if (!lacksCopies)
        return false;
    const bool firstCheck = !std::exchange (request.stretchesRetried, true);
    return dispatcher.shouldWaitForStretching (method, params, firstCheck);
}

const std::optional<RpcServer::LiveNoteRequest>& RpcServer::liveNoteOf (PendingRequest& request)
{
    namespace sc = schema::commands;
    if (request.liveNote)
        return *request.liveNote;
    auto& note = request.liveNote.emplace();

    const auto message = nlohmann::json::parse (request.message, nullptr, /*allow_exceptions*/ false);
    if (!message.is_object() || !message.contains ("method") || !message["method"].is_string())
        return note;
    const auto method = message["method"].get<std::string>();
    const bool ends = method == sc::TrackNoteOff::name;
    if (!ends && method != sc::TrackNoteOn::name && method != sc::TrackPlayNote::name)
        return note;
    const auto params = message.value ("params", nlohmann::json());
    if (params.is_object() && params.contains ("trackId") && params["trackId"].is_string() &&
        params.contains ("pitch") && params["pitch"].is_number())
        note = LiveNoteRequest{ends, {params["trackId"].get<std::string>(), params["pitch"].get<double>()}};
    return note;
}

std::optional<RpcServer::PendingRequest> RpcServer::takeNextRequest (std::map<std::uint64_t, WaitingNotes>& held)
{
    for (std::size_t index = 0;; ++index)
    {
        PendingRequest* candidate = nullptr;
        {
            const std::lock_guard lock (queueMutex);
            if (index >= queue.size())
                return std::nullopt;
            candidate = &queue[index];
        }
        // Network threads only append, which keeps references to the elements of a deque valid.
        const auto waiting = held.find (candidate->client);
        const bool behindWaiting = waiting != held.end();
        // The end of a note that sounds already does not wait. One whose start waits keeps its place behind it.
        const bool endsSoundingNote = behindWaiting && liveNoteOf (*candidate) && liveNoteOf (*candidate)->ends &&
                                      waiting->second.count (liveNoteOf (*candidate)->key) == 0;
        if (!endsSoundingNote && (behindWaiting || shouldHold (*candidate)))
        {
            startWait (*candidate);
            if (candidate->disconnected)
            {
                // Now, not after the render. Once more when it is its turn, for those its waiting requests start.
                dispatcher.releaseLiveNotesOf (candidate->client);   // T-125
                dispatcher.releaseLiveWatchesOf (candidate->client); // T-127
            }
            auto& waitingNotes = held[candidate->client];
            if (const auto& note = liveNoteOf (*candidate); note && !note->ends)
                waitingNotes.insert (note->key);
            continue;
        }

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
    std::map<std::uint64_t, WaitingNotes> held;

    for (;;)
    {
        auto request = takeNextRequest (held);
        if (!request)
            break;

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

        auto& context = dispatcher.context();
        const auto generationBefore = context.projectGeneration();
        context.setCaller (request->client); // T-101: gesture ids are per client
        if (request->wait)
            context.setExpectedProjectGeneration (request->wait->projectGeneration); // T-132
        auto outcome = [&]
        {
            // T-132: the wait was in the queue; one inside the command would hold up every client.
            const model::StretchedAudioCache::ScopedNoWaiting noWaiting (stretchedAudioCache (context.engine()));
            const model::TempoDetections::ScopedNoWaiting noDetecting (context.tempoDetections()); // T-133
            return handleJsonRpcMessage (request->message, dispatcher, request->access);
        }();
        context.setExpectedProjectGeneration (std::nullopt);
        context.setCaller (0);
        if (context.projectGeneration() != generationBefore)
            expectCurrentProject (request->client);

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

    requestsWait = !held.empty();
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
