#include "vibe/rpc/RpcServer.h"

#include "WebSocketTransport.h"
#include "vibe/EngineHost.h"
#include "vibe/audio/MidiControllers.h"
#include "vibe/audio/PlaybackBrake.h"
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
/** T-207: serveDuringCommand() leaves further requests for the next interlude after this time, so that a client that
    asks without pause cannot bring the running command to a halt. */
constexpr std::chrono::milliseconds maxServingTime{10};
/** How long requests run one after the other before the rest of the message loop gets a turn (T-213). */
constexpr std::chrono::milliseconds maxProcessingTime{10};

bool isStop (std::string_view method) noexcept
{
    return method == schema::commands::TransportStop::name || method == schema::commands::TransportPause::name;
}

/** T-149: samples.stopPreview waits for nothing either. */
bool isPreviewStop (std::string_view method) noexcept
{
    return method == schema::commands::SamplesStopPreview::name;
}

/** T-207: whether the message is a transport.stop or transport.pause. Network thread: parses only short messages. */
bool looksLikeStop (const std::string& message)
{
    constexpr std::size_t longest = 512;
    if (message.size() > longest || message.find ("transport.") == std::string::npos)
        return false;
    const auto request = nlohmann::json::parse (message, nullptr, /*allow_exceptions*/ false);
    if (!request.is_object() || request.value ("jsonrpc", nlohmann::json()) != "2.0")
        return false;
    const auto method = request.find ("method");
    return method != request.end() && method->is_string() && isStop (method->get_ref<const std::string&>());
}

/** T-213: whether a changing command can change what transport.get returns (transport.stop and transport.pause take
    effect before they run). */
bool affectsTransport (std::string_view method) noexcept
{
    const auto startsWith = [method] (std::string_view prefix) { return method.substr (0, prefix.size()) == prefix; };
    return !isStop (method) && (startsWith ("transport.") || startsWith ("edit.") || startsWith ("project.") ||
                                startsWith ("version.") || startsWith ("recovery."));
}

/** Every absolute path among the strings in `value`. */
void collectFiles (const nlohmann::json& value, std::vector<juce::File>& files)
{
    if (value.is_structured())
        for (const auto& child : value)
            collectFiles (child, files);
    if (!value.is_string())
        return;
    const auto& text = value.get_ref<const std::string&>();
    if (const auto path = juce::String::fromUTF8 (text.data(), static_cast<int> (text.size()));
        juce::File::isAbsolutePath (path))
        files.emplace_back (path);
}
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

    brake = playbackBrake (dispatcher.context().engine()); // T-207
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
        controllers->setButtonHandler ([this] (audio::TransportButton button, audio::PlaybackBrake::Token stop)
                                       { submitTransportButton (button, std::move (stop)); });
    dispatcher.context().setInterlude ([this] { return runInterlude(); }); // T-207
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
        dispatcher.context().setInterlude ({});
        dispatcher.backgroundJobs().stop(); // T-213
        dispatcher.fileReads().stop();      // T-149
        if (auto* controllers = midiControllers (dispatcher.context().engine()))
            controllers->setButtonHandler ({});
    }
    transport.reset();
    cancelPendingUpdate();
    requestsWait = false;
    outputs.clear();
    finishedJobs.clear();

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
    // T-207: from now on, so that it counts also if the message thread is busy.
    audio::PlaybackBrake::Token stop;
    if (access == commands::AccessLevel::full && looksLikeStop (message))
        stop = audio::PlaybackBrake::Token (brake);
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
        queue.back().stop = std::move (stop);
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

void RpcServer::submitTransportButton (audio::TransportButton button, audio::PlaybackBrake::Token stop)
{
    JUCE_ASSERT_MESSAGE_THREAD;
    {
        const std::lock_guard lock (queueMutex);
        queue.push_back (PendingRequest{localClient, commands::AccessLevel::full, {}, false, button});
        queue.back().stop = std::move (stop);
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
    sendEndedPreviews(); // T-149: not about the project, so also during a command
    // Inside a running command (nested dispatch loop, e.g. of live.getData) the project may be mid-change, except while
    // live.getData listens: then the meters go on.
    if (processing)
    {
        if (interrupted) // T-207
            updateButtonLights();
        if (interrupted || isListening())
            sendMeters();
        return;
    }

    // T-101: abandoned gestures (no call for a while) are closed.
    if (dispatcher.context().gestures().size() > 0 || !dispatcher.context().previews().empty())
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

void RpcServer::sendEndedPreviews()
{
    for (const auto& ended : dispatcher.context().previewPlayer().takeEnded())
        if (auto notification = makePreviewEndedNotification (ended); !notification.empty())
            transport->broadcast (std::move (notification));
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

void RpcServer::startWait (PendingRequest& request, bool forJobs)
{
    if (!request.wait)
        request.wait = Wait{std::chrono::steady_clock::now(), dispatcher.context().projectGeneration()};
    else if (request.wait->forJobs && !forJobs)
        request.wait->since = std::chrono::steady_clock::now(); // see mustWaitForJobs()
    request.wait->forJobs = forJobs;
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
    const bool mayNeedTempo = // of the message or of a command in its batch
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

    const auto& method = methodOf (request);
    if (method.empty())
        return false;
    const auto params = nlohmann::json::parse (request.message).value ("params", nlohmann::json::object());
    if (!params.is_object())
        return false;

    // It fails now (project_changed), unless it is only about a file.
    const bool otherProject = request.wait && request.wait->projectGeneration != context.projectGeneration();
    const bool needsProject = method != schema::commands::AnalysisDetectTempo::name || params.contains ("clipId");
    if (otherProject && needsProject)
        return false;

    const bool mayRun = request.access != commands::AccessLevel::read || !dispatcher.isMutating (method);
    if (mayNeedTempo && mayRun)
    {
        request.tempos = dispatcher.holdTemposFor (method, params);
        if (!request.tempos.isFinished())
            return true;
    }
    if (!lacksCopies)
        return false;
    const bool firstCheck = !std::exchange (request.stretchesRetried, true);
    return dispatcher.shouldWaitForStretching (method, params, firstCheck);
}

bool RpcServer::mustWaitForJobs (PendingRequest& request)
{
    if (request.disconnected || request.button)
        return false;
    const auto waits = [&]
    {
        if (dispatcher.backgroundJobs().isFull() && dispatcher.isBackgroundJob (methodOf (request)))
            return true;
        if (outputs.empty())
            return false;
        if (!request.files)
        {
            request.files.emplace();
            collectFiles (nlohmann::json::parse (request.message, nullptr, /*allow_exceptions*/ false), *request.files);
        }
        return std::any_of (
            outputs.begin(), outputs.end(), [&] (const Output& output)
            { return std::find (request.files->begin(), request.files->end(), output.file) != request.files->end(); });
    }();
    request.heldForJobs = waits;
    // The time it may wait for stretched audio (T-132) begins afterwards, also if it only waited behind such a request.
    if (!waits && request.wait && request.wait->forJobs)
        request.wait->since = std::chrono::steady_clock::now();
    return waits;
}

JsonRpcOutcome RpcServer::runRequest (PendingRequest& request)
{
    juce::File output;
    const auto& method = methodOf (request);
    if (method == schema::commands::ProjectRender::name || method == schema::commands::ExportAudio::name)
    {
        const auto message = nlohmann::json::parse (request.message, nullptr, /*allow_exceptions*/ false);
        if (const auto params = message.value ("params", nlohmann::json()); params.is_object())
            if (std::vector<juce::File> files; params.contains ("path"))
            {
                collectFiles (params["path"], files);
                if (files.size() == 1)
                    output = files.front();
            }
    }
    // Without its client an analysis is of no use, but a file is: like every command that was sent, it is carried out.
    const auto owner = output == juce::File() ? request.client : localClient;
    const Background background{owner, [this, client = request.client, output] (JsonRpcOutcome outcome)
                                { jobFinished ({client, output, std::move (outcome)}); }};
    auto outcome = handleJsonRpcMessage (request.message, dispatcher, request.access, Turn::own, &background);
    if (outcome.runsOn && output != juce::File())
        outputs.push_back ({request.client, output});
    return outcome;
}

void RpcServer::jobFinished (FinishedJob job)
{
    JUCE_ASSERT_MESSAGE_THREAD;
    const auto output = std::find_if (outputs.begin(), outputs.end(), [&] (const Output& candidate)
                                      { return candidate.client == job.client && candidate.file == job.output; });
    if (output != outputs.end())
        outputs.erase (output);
    finishedJobs.push_back (std::move (job));
    sendFinishedJobs();
    triggerAsyncUpdate(); // requests may have waited for it
}

void RpcServer::sendFinishedJobs()
{
    // Inside a command that runs a message loop of its own the project may be mid-change; processQueue() does it then.
    if (processing && !interrupted)
        return;
    for (auto& job : std::exchange (finishedJobs, {}))
    {
        if (transport == nullptr)
            return;
        if (job.outcome.response)
            transport->send (job.client, std::move (*job.outcome.response));
        if (job.outcome.projectChanged)
            if (auto notification = makeProjectChangedNotification (dispatcher, job.outcome.method, ++version);
                !notification.empty())
                transport->broadcast (std::move (notification));
    }
}

void RpcServer::releaseClient (std::uint64_t client)
{
    dispatcher.releaseLiveNotesOf (client);               // T-125
    dispatcher.releaseLiveWatchesOf (client);             // T-127
    dispatcher.context().previewPlayer().stopOf (client); // T-149
    dispatcher.backgroundJobs().cancel (client);          // T-213: not what writes a file, see runRequest()
    dispatcher.fileReads().cancel (client);               // T-149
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

bool RpcServer::changesProject (const std::string& method) const
{
    return !isStop (method) && dispatcher.isMutating (method) && !dispatcher.runsInBackground (method);
}

bool RpcServer::mayPass (PendingRequest& request, const HeldClient& waiting)
{
    // The end of a note that sounds already does not wait. One whose start waits keeps its place behind it.
    if (const auto& note = liveNoteOf (request); note && note->ends && waiting.notes.count (note->key) == 0)
        return true;
    if (request.disconnected || request.button || request.repeat)
        return false;
    if (isPreviewStop (methodOf (request)))
        return true;
    if (!waiting.forJobs)
        return false;

    using commands::DuringCommand;
    const auto& method = methodOf (request);
    if (isStop (method))
        return true;
    const auto kind = commands::CommandDispatcher::duringCommand (method);
    const bool passes = method == schema::commands::TransportGet::name ? !waiting.changesTransport
                        : method == schema::commands::MixerGetMeters::name
                            ? true
                            : kind == DuringCommand::read && !waiting.changes;
    return passes && !mustWaitForJobs (request);
}

std::optional<RpcServer::PendingRequest> RpcServer::takeNextRequest (std::map<std::uint64_t, HeldClient>& held)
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
        if (behindWaiting ? !mayPass (*candidate, waiting->second)
                          : mustWaitForJobs (*candidate) || shouldHold (*candidate))
        {
            auto& client = held[candidate->client];
            if (!behindWaiting)
                client.forJobs = candidate->heldForJobs;
            startWait (*candidate, client.forJobs);
            if (candidate->disconnected)
                releaseClient (candidate->client); // now, and once more when it is its turn, for what still waits
            if (const auto& note = liveNoteOf (*candidate); note && !note->ends)
                client.notes.insert (note->key);
            const auto& method = methodOf (*candidate);
            const bool changes = changesProject (method);
            client.changes = client.changes || changes;
            client.changesTransport = client.changesTransport || (changes && affectsTransport (method));
            client.startsPreview = client.startsPreview || method == schema::commands::SamplesStartPreview::name;
            client.plays = client.plays || method == schema::commands::TransportPlay::name ||
                           method == schema::commands::TransportRecord::name;
            continue;
        }

        if (behindWaiting && ((waiting->second.plays && isStop (methodOf (*candidate))) ||
                              (waiting->second.startsPreview && isPreviewStop (methodOf (*candidate)))))
        {
            // It stops what plays now, and again in its place, after the waiting request to play.
            PendingRequest early{candidate->client, candidate->access, candidate->message};
            early.stop = std::move (candidate->stop);
            candidate->repeat = methodOf (*candidate);
            startWait (*candidate, true);
            return early;
        }

        return removeRequest (index);
    }
}

RpcServer::PendingRequest RpcServer::removeRequest (std::size_t index)
{
    const std::lock_guard lock (queueMutex);
    const auto position = queue.begin() + static_cast<std::ptrdiff_t> (index);
    auto request = std::move (*position);
    queue.erase (position);
    if (const auto totals = pendingTotals.find (request.client); !request.disconnected && totals != pendingTotals.end())
    {
        totals->second.bytes -= request.message.size();
        if (--totals->second.count == 0)
            pendingTotals.erase (totals);
    }
    return request;
}

const std::string& RpcServer::methodOf (PendingRequest& request)
{
    if (!request.method)
    {
        request.method.emplace();
        const auto message = nlohmann::json::parse (request.message, nullptr, /*allow_exceptions*/ false);
        if (message.is_object() && message.contains ("method") && message["method"].is_string())
            request.method = message["method"].get<std::string>();
    }
    return *request.method;
}

bool RpcServer::runInterlude()
{
    JUCE_ASSERT_MESSAGE_THREAD;
    // Only for commands that this server runs. A recording that was just started waits for the message loop; it must
    // not start in the middle of a command.
    auto* const project = dispatcher.context().project();
    if (!processing || interrupted || (project != nullptr && project->recorder().isStartPending()))
        return true;

    const juce::ScopedValueSetter<bool> scope (interrupted, true, false);
    const auto noAutosave = dispatcher.holdAutosave();
    // The running command's caller; the requests served here have their own.
    auto& context = dispatcher.context();
    const auto caller = context.caller();
    const auto expected = context.expectedProjectGeneration();
    context.setExpectedProjectGeneration (std::nullopt);
    serveDuringCommand();
    const bool goOn = juce::MessageManager::getInstance()->runDispatchLoopUntil (1);
    context.setCaller (caller);
    context.setExpectedProjectGeneration (expected);
    return goOn && transport != nullptr;
}

void RpcServer::serveDuringCommand()
{
    if (serving || transport == nullptr)
        return;
    const juce::ScopedValueSetter<bool> scope (serving, true, false);

    namespace sc = schema::commands;
    using commands::DuringCommand;
    auto& context = dispatcher.context();
    auto* const project = context.project();
    const bool recording = project != nullptr && project->recorder().isTakePending();
    std::set<std::uint64_t> changing;            // clients with a waiting change: their reads stay behind it
    std::set<std::uint64_t> changingTransport;   // T-213: the same for transport.get
    std::set<std::uint64_t> behindRender;        // T-132: clients whose render waits for stretched audio
    std::map<std::uint64_t, WaitingNotes> notes; // live notes whose start waits, by client
    bool playWaits = false;                      // a request to play or record waits
    std::set<std::uint64_t> startingPreview;     // T-149: clients whose samples.startPreview waits
    const auto noteChange = [&] (std::uint64_t client, const std::string& method)
    {
        if (!changesProject (method))
            return;
        changing.insert (client);
        if (affectsTransport (method))
            changingTransport.insert (client);
    };
    if (runningChange) // T-213: also behind the command that runs now
        noteChange (runningChange->first, runningChange->second);
    const auto started = std::chrono::steady_clock::now();

    for (std::size_t index = 0; std::chrono::steady_clock::now() - started < maxServingTime;)
    {
        PendingRequest* candidate = nullptr;
        {
            const std::lock_guard lock (queueMutex);
            if (index >= queue.size())
                return;
            candidate = &queue[index]; // stays valid, see takeNextRequest()
        }
        const auto client = candidate->client;

        if (candidate->disconnected)
        {
            // As in takeNextRequest(): what can be heard ends now, the rest when it is its turn.
            releaseClient (client);
            ++index;
            continue;
        }

        if (candidate->repeat)
        {
            ++index;
            continue;
        }

        const auto button = candidate->button;
        std::string method;
        if (button)
            method = commandFor (*button, static_cast<bool> (candidate->stop)).value_or ("");
        else
            method = methodOf (*candidate);

        const auto kind = commands::CommandDispatcher::duringCommand (method);
        bool now = kind == DuringCommand::live || (kind == DuringCommand::read && changing.count (client) == 0);
        if (method == sc::TransportGet::name && changingTransport.count (client) > 0)
            now = false;
        if (candidate->wait && !candidate->wait->forJobs)
            behindRender.insert (client); // T-132
        if (behindRender.count (client) > 0)
            now = false;
        if (isStop (method) && recording)
            now = false; // finishing the take changes the project; the brake stops it (T-213)
        if (const auto& note = liveNoteOf (*candidate); note && !button)
        {
            if (!note->ends)
                notes[client].insert (note->key);
            else
                now = notes[client].count (note->key) == 0;
        }
        const bool stopsPreview = !button && isPreviewStop (method);
        if (stopsPreview)
            now = true;
        if (now && !button && !isStop (method) && mustWaitForJobs (*candidate))
            now = false; // T-213

        if (!now)
        {
            if (!button)
                noteChange (client, method);
            playWaits = playWaits || method == sc::TransportPlay::name || method == sc::TransportRecord::name;
            if (!button && method == sc::SamplesStartPreview::name)
                startingPreview.insert (client);
            ++index;
            continue;
        }

        if (kind == DuringCommand::read && method != sc::ProjectGet::name && method != sc::TrackList::name)
            detailsRead = true;

        // Also a stop that is meant for a start that waits stops at once what plays now.
        const bool stopsAgain = stopsPreview ? startingPreview.count (client) > 0 : isStop (method) && playWaits;
        if (!isStop (method) && !stopsAgain)
        {
            const auto request = removeRequest (index);
            context.setCaller (request.client);
            auto outcome = handleJsonRpcMessage (request.message, dispatcher, request.access, Turn::duringCommand);
            if (outcome.response)
                transport->send (request.client, std::move (*outcome.response));
            continue;
        }

        if (button)
        {
            runStop (method, true);
        }
        else
        {
            context.setCaller (client);
            auto outcome =
                handleJsonRpcMessage (candidate->message, dispatcher, candidate->access, Turn::duringCommand);
            if (outcome.response)
                transport->send (client, std::move (*outcome.response));
            if (outcome.projectChanged)
                if (auto notification = makeProjectChangedNotification (dispatcher, method, ++version);
                    !notification.empty())
                    transport->broadcast (std::move (notification));
        }
        if (stopsAgain)
        {
            candidate->repeat = method;
            candidate->stop.release();
            ++index;
        }
        else
        {
            (void)removeRequest (index);
        }
    }
}

void RpcServer::runStop (const std::string& command, bool duringCommand)
{
    const auto result = duringCommand ? dispatcher.dispatchDuringCommand (command, nullptr, commands::AccessLevel::full)
                                      : dispatcher.dispatch (command);
    if (!result.ok() || transport == nullptr)
        return;
    if (auto notification = makeProjectChangedNotification (dispatcher, command, ++version); !notification.empty())
        transport->broadcast (std::move (notification));
}

void RpcServer::processQueue()
{
    JUCE_ASSERT_MESSAGE_THREAD;

    // Re-entered from a nested dispatch loop (a command such as live.getData is still running):
    // leave the queue alone; the outer call continues with it once that command has finished.
    // A command that is interrupted (T-207) lets some of it run now.
    if (processing)
    {
        if (interrupted)
            serveDuringCommand();
        return;
    }

    processing = true;
    std::map<std::uint64_t, HeldClient> held;
    const auto started = std::chrono::steady_clock::now();

    for (;;)
    {
        // T-213: busy clients must not keep the rest of the message loop waiting: steps of renders, timers, the window.
        if (std::chrono::steady_clock::now() - started > maxProcessingTime)
        {
            triggerAsyncUpdate();
            break;
        }
        auto request = takeNextRequest (held);
        if (!request)
            break;

        if (request->disconnected)
        {
            releaseClient (request->client);
            broadcastClosedGestures (dispatcher.closeGesturesOf (request->client));
            if (transport == nullptr)
                break;
            updateLiveWatches();
            continue;
        }

        if (request->repeat || request->button)
        {
            if (request->repeat && isPreviewStop (*request->repeat)) // T-149; it may name a certain preview
                (void)handleJsonRpcMessage (request->message, dispatcher, request->access);
            else if (request->button && !request->repeat)
                runTransportButton (*request->button, static_cast<bool> (request->stop));
            else if (auto* project = dispatcher.context().project();
                     project != nullptr &&
                     (project->playback().isPlayRequested() || model::isActuallyPlaying (project->edit()) ||
                      project->recorder().isActive()))
                runStop (*request->repeat, false); // also a start that is pending, and a take: a stop during one waits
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
        detailsRead = false;
        if (dispatcher.isMutating (methodOf (*request)))
            runningChange.emplace (request->client, methodOf (*request)); // T-213
        auto outcome = [&]
        {
            // T-132: the wait was in the queue; one inside the command would hold up every client.
            const model::StretchedAudioCache::ScopedNoWaiting noWaiting (stretchedAudioCache (context.engine()));
            const model::TempoDetections::ScopedNoWaiting noDetecting (context.tempoDetections()); // T-133
            return runRequest (*request);
        }();
        runningChange.reset();
        context.setExpectedProjectGeneration (std::nullopt);
        context.setCaller (0);
        if (context.projectGeneration() != generationBefore)
            expectCurrentProject (request->client);

        // stop() may have been called by a command (e.g. a future shutdown command) or from a nested loop.
        if (transport == nullptr)
            break;

        if (outcome.response.has_value())
            transport->send (request->client, std::move (*outcome.response));

        // T-207: a batch that failed changed nothing in the end, but clients may have read details in between.
        const bool isBatch = outcome.method == schema::commands::EditBatch::name;
        if (outcome.projectChanged || (detailsRead && isBatch))
        {
            // In a large project the graph (built before the response), the snapshot and its text take long together:
            // others are served in between.
            if (isBatch)
            {
                if (runInterlude())
                {
                    (void)dispatcher.projectSnapshot(); // kept for the notification
                    (void)runInterlude();
                }
                if (transport == nullptr)
                    break;
            }
            ++version;
            if (auto notification = makeProjectChangedNotification (dispatcher, outcome.method, version);
                !notification.empty())
                transport->broadcast (std::move (notification));
        }
        updateLiveWatches();
    }

    requestsWait = !held.empty();
    processing = false;
    sendFinishedJobs();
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
    if (transport == nullptr || (processing && !interrupted && !isListening()))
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

std::optional<std::string_view> RpcServer::commandFor (audio::TransportButton button, bool stops)
{
    if (stops && button == audio::TransportButton::playPause && dispatcher.context().project() != nullptr &&
        brake->isEngaged())
        return schema::commands::TransportPause::name;
    return commands::commandForTransportButton (dispatcher, button);
}

void RpcServer::runTransportButton (audio::TransportButton button, bool stops)
{
    const auto command = commandFor (button, stops);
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
