#pragma once

#include "vibe/audio/PlaybackBrake.h"
#include "vibe/audio/TransportButtons.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/rpc/JsonRpc.h"

#include <juce_events/juce_events.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace vibe::rpc
{
class WebSocketTransport;

/** Default TCP port of the engine's RPC server. */
inline constexpr int defaultRpcPort = 7653;

struct RpcServerOptions
{
    /** TCP port; 0 picks a free ephemeral port (read it back with RpcServer::port()). */
    int port = defaultRpcPort;

    /** Larger incoming messages close the connection with 1009. */
    std::size_t maxIncomingMessageBytes = 4 * 1024 * 1024;

    /** Unsent outgoing data per client; a client that stops reading is closed with 1008 beyond this. */
    std::size_t maxOutgoingQueueBytes = 8 * 1024 * 1024;

    /** Requests of one client waiting for the message thread; one more closes the client with 1008. */
    std::size_t maxPendingRequestsPerClient = 1024;

    /** Bytes of those waiting requests; exceeding it also closes the client with 1008. */
    std::size_t maxPendingRequestBytesPerClient = 32 * 1024 * 1024;

    /** Interval of the mixer.meters notification while the transport plays (T-050); 50 ms = 20 Hz. */
    int meterIntervalMilliseconds = 50;

    /** T-127: interval of the live.data notifications while a client watches something; 33 ms = 30 Hz. */
    int liveDataIntervalMilliseconds = 33;

    /** T-101: an open live control gesture without a call for this long is closed (commands::Gestures.h). */
    int gestureIdleTimeoutMilliseconds = static_cast<int> (commands::gestureIdleTimeout.count());
};

/**
    Exposes the command layer as JSON-RPC 2.0 over WebSocket on 127.0.0.1 (docs/ARCHITECTURE.md §1, §3).

    - Binds to 127.0.0.1 only; connections from non-loopback peers or disallowed browser origins are
      closed (vibe/rpc/ConnectionPolicy.h).
    - Protocol and error codes: vibe/rpc/JsonRpc.h. One JSON-RPC request per WebSocket text message.
    - Limits (RpcServerOptions): incoming message size, requests waiting per client, and unsent outgoing
      data per client. Responses and notifications are queued per client and written by a sender thread,
      so a client that stops reading never blocks the message thread; it is closed when its queue is full.
    - After every successful command whose schema has `mutates: true`, a `project.changed` notification
      (schema/notifications/project.changed.json) is sent to all connected clients, after the response to
      the client that sent the command.
    - Access levels (T-024): a client picks `full` (default) or `read` with the query of its WebSocket URL
      (`ws://127.0.0.1:7653/?access=read`); an invalid query closes it with 1008. On a read connection every
      `mutates: true` command fails with `permission_denied` (-32012); it still receives project.changed.
    - Level meters (T-050): while a project is open, its transport is playing and a client is connected, a
      `mixer.meters` notification (schema/notifications/mixer.meters.json, the mixer.getMeters result) is sent to
      all clients every meterIntervalMilliseconds; none while stopped. Not sent while a command is running (live.getData
      excepted).
    - Recording progress (T-073): while the open project records (transport.record, including its count-in) and a
      client is connected, a `transport.recordingProgress` notification is sent every meterIntervalMilliseconds,
      before mixer.meters, under the same conditions. A change the engine made on its own between commands
      (CommandDispatcher::takeEngineChanges: a take Tracktion ended by itself, a recording that could not start) is
      broadcast from the same timer as project.changed with cause transport.record and a reason (T-110).
    - Live data (T-127): while a client watches a device or track (live.watch), `live.data` is sent every
      liveDataIntervalMilliseconds, to the clients that watch it only. The timer runs only while there are watches, and
      does nothing while a command is running, except live.getData (its nested loop also lets the meters go on). A
   client that does not keep up misses messages. A client's watches end when it disconnects; when a target or the
   project goes away, its watchers get `live.ended` after the project.changed.
    - Live control gestures (T-101): commands run with the client id as CommandContext::caller(). When a client
      disconnects, its open gestures are closed (in order after its queued requests), and gestures idle for
      gestureIdleTimeoutMilliseconds are closed by the timer; each closed gesture that recorded an undo step is
      followed by a project.changed broadcast (cause: the gesture's command).

    - Transport buttons of MIDI keyboards (T-190): while listening, the server is the button handler of the engine's
      audio::MidiControllers. A press is queued like a client's request and runs the command of the UI's button
      (commands::commandForTransportButton). If that fails, `transport.buttonRefused` is broadcast. The timer shows the
      transport state on the button lights.

    Threading: network threads only queue incoming messages. Commands run on the JUCE message thread,
    strictly one at a time in arrival order: a command that spins a nested dispatch loop
    (live.getData, ADR-012) never lets another queued command start before it has finished.
    Exception to the arrival order (T-132): a command that renders warped clips whose stretched audio is still being
    made waits in the queue, with all later requests of its client, while other clients' commands run. Only a
    track.noteOff does not wait behind it, unless the start of that note waits too. After
    StretchedAudioCache::waitLimitSeconds() it runs anyway and fails with still_stretching: commands started here never
    wait themselves. If another client replaced the open project meanwhile, the waiting requests that need an open
    project fail with project_changed. Transport buttons (T-190) never wait. Live data (T-127) goes on for every client,
    also for the waiting one; its live.watch and live.unwatch requests wait like any other. Its watches and live notes
    end as soon as it disconnects.
    A command that needs the tempo of an audio file waits in the same way until it is detected (T-133,
    CommandDispatcher::holdTemposFor()); after the limit it fails with still_detecting.

    Long commands (T-207, docs/decisions/T-207.md): edit.batch between its commands, and the import of a file while it
    is copied, let other work in every CommandContext::interludeInterval. Meters, live data and the window go on, and
    reading requests, transport.stop, transport.pause and the buttons for them are served
    (CommandDispatcher::duringCommand). Everything else waits in the queue, in order; a client's reads wait behind its
    own running or waiting changes. A stop that the message thread cannot serve in time, because a single step takes
    long, is carried out by the audio thread first (audio::PlaybackBrake). That ends a recording, too; the take becomes
    clips when the command is over (T-213). After an edit.batch the same requests are served once more between its
    response, the project snapshot and project.changed, which take long in a large project.

    Renders and analyses (T-213, docs/decisions/T-213.md): project.render, export.audio, analysis.analyze and
    analysis.audition only copy what they need when it is their turn (CommandDispatcher::dispatchInBackground); then
    every request runs as usual, also those of the same client, and the response follows when the render is done. So
    responses can come in another order than the requests. They describe the project at their turn. A request that names
    the file a render is writing waits for it, and so does one that would start a ninth render or analysis. The later
    requests of its client wait behind it, except stop, pause, note-off, meters and the reads that do not depend on a
    waiting change. When a client disconnects, its analyses are given up; its files are
    still written.

    Sample previews (T-149, docs/decisions/T-149.md): samples.stopPreview waits for no other request. If a
    samples.startPreview of its client waits, it stops what plays now and once more after that start. samples.getPeaks
    runs beside the commands, like renders but without waiting for them (commands::FileReads).

    Construct, start, stop and destroy on the message thread.
*/
class RpcServer final : private juce::AsyncUpdater, private juce::Timer
{
public:
    RpcServer (commands::CommandDispatcher& dispatcher, RpcServerOptions options = {});
    ~RpcServer() override;

    RpcServer (const RpcServer&) = delete;
    RpcServer& operator= (const RpcServer&) = delete;

    /** Starts listening. Returns an error message (e.g. port in use) on failure. */
    [[nodiscard]] std::optional<std::string> start();

    /** Closes all connections and stops listening; queued requests are dropped. */
    void stop();

    /** The listening port (the actual one if options.port was 0); 0 when not listening. */
    [[nodiscard]] int port() const noexcept;

    /** Number of accepted, connected clients. Thread-safe. */
    [[nodiscard]] std::size_t clientCount() const;

    /** Queues a command from inside the process (T-044: a parameter change made in a plugin editor window, see
        commands::parameterGestureCommand) behind the clients' requests. It runs like a client's JSON-RPC
        notification with full access: no response, and project.changed is broadcast to all clients if it mutates.
        Failures are only visible in the engine's log (none: the command's result is dropped). Message thread. */
    void submitLocalCommand (std::string_view method, const nlohmann::json& params);

    /** T-190: queues the press of a transport button. Message thread. */
    void submitTransportButton (audio::TransportButton button, audio::PlaybackBrake::Token stop = {});

    /** Number of project.changed notifications broadcast so far (= the latest `version`). */
    [[nodiscard]] std::uint64_t projectVersion() const noexcept { return version; }

private:
    /** T-132: a request that could not run when it was its turn, or that is behind one. */
    struct Wait
    {
        std::chrono::steady_clock::time_point since;
        /** The project it is meant for (CommandContext::projectGeneration()): the one that was open then, or that its
            own client opened since. */
        std::uint64_t projectGeneration = 0;
        bool forJobs = false; ///< T-213: only for background jobs, see HeldClient::forJobs
    };

    /** T-132: a request that starts or ends a live note. */
    struct LiveNoteRequest
    {
        bool ends = false;
        std::pair<std::string, double> key; ///< track id and pitch
    };

    /** T-132: the live notes whose start is among the requests a client has waiting. */
    using WaitingNotes = std::set<std::pair<std::string, double>>;

    /** T-132, T-213: a client whose next request waits, and what is among its waiting requests. */
    struct HeldClient
    {
        WaitingNotes notes;
        bool forJobs = false;          ///< it waits for a file or a free place, not for stretched audio (T-213)
        bool changes = false;          ///< something that changes the project: its own reads wait behind it
        bool changesTransport = false; ///< the same for transport.get
        bool plays = false;            ///< a request to play or record
        bool startsPreview = false;    ///< T-149: a samples.startPreview
    };

    struct PendingRequest
    {
        std::uint64_t client;
        commands::AccessLevel access;
        std::string message;
        /** T-101: not a request: the client disconnected (close its gestures). */
        bool disconnected = false;
        /** T-190: not a message: a transport button of a MIDI keyboard. */
        std::optional<audio::TransportButton> button = {};
        audio::PlaybackBrake::Token stop = {};    ///< T-207: of a transport.stop, transport.pause or button that stops
        std::optional<Wait> wait = std::nullopt;  ///< T-132; message thread only
        model::TempoDetections::Hold tempos = {}; ///< T-133: what it needs of them; message thread only
        bool stretchesRetried = false;            ///< T-132: failed stretches were tried again; message thread only
        /** T-132: set when first needed (then nullopt inside: no live note); message thread only. */
        std::optional<std::optional<LiveNoteRequest>> liveNote = std::nullopt;
        std::optional<std::string> method = std::nullopt; ///< T-207: methodOf(); message thread only
        /** T-207: a stop or pause that ran early, during a command, ahead of a request to play. It runs again in its
            place if playback runs then, so that the last request wins. Already answered. T-149: likewise a
            samples.stopPreview ahead of a samples.startPreview of its client. */
        std::optional<std::string> repeat = std::nullopt;
        bool heldForJobs = false; ///< T-213: see mustWaitForJobs(); message thread only
        /** T-213: the absolute paths in its params, set when first needed; message thread only. */
        std::optional<std::vector<juce::File>> files = std::nullopt;
    };

    /** T-213: a background job that writes a file. */
    struct Output
    {
        std::uint64_t client = 0;
        juce::File file;
    };

    /** T-213: a background job is done. */
    struct FinishedJob
    {
        std::uint64_t client = 0;
        juce::File output; ///< if it wrote one
        JsonRpcOutcome outcome;
    };

    void handleAsyncUpdate() override;
    /** Meter notification tick (T-050). */
    void timerCallback() override;
    /** Network thread: queues a request; false if the client exceeded its pending-request limits. */
    bool enqueue (std::uint64_t client, commands::AccessLevel access, std::string message);
    void processQueue();
    /** Takes the first request that may run now; nullopt if there is none. `held`: clients whose next request waits,
        during one processQueue(). */
    std::optional<PendingRequest> takeNextRequest (std::map<std::uint64_t, HeldClient>& held);
    /** T-213: whether the request may run before the requests of its client that wait. */
    bool mayPass (PendingRequest& request, const HeldClient& waiting);
    /** T-213: whether the client's later reads must see what the command does. A render only writes a file. */
    [[nodiscard]] bool changesProject (const std::string& method) const;
    /** Removes and returns the request at `index` of the queue. */
    PendingRequest removeRequest (std::size_t index);
    /** T-207: the command name in the message; empty if there is none. Reads the message only once. */
    static const std::string& methodOf (PendingRequest& request);
    /** T-207: runs the requests that may run while a command is interrupted, for a short while. */
    void serveDuringCommand();
    /** T-207: CommandContext::Interlude: serveDuringCommand(), then the message loop for a moment. */
    bool runInterlude();
    /** T-213: true if the request has to wait for background jobs: it names a file that one of them is writing (e.g. it
        imports a render), or it would start another one and there are too many. */
    bool mustWaitForJobs (PendingRequest& request);
    /** T-213: runs a request, or only starts it if it has a long part. */
    JsonRpcOutcome runRequest (PendingRequest& request);
    void jobFinished (FinishedJob job);
    /** Sends the outcomes of finished jobs, unless the project may be mid-change now. */
    void sendFinishedJobs();
    /** A client is gone: what can be heard of it, its live data and its background jobs end now. */
    void releaseClient (std::uint64_t client);
    /** T-207: runs a stop or pause without a response, and tells all clients. */
    void runStop (const std::string& command, bool duringCommand);
    /** T-132: what the request does with a live note, if anything. Reads the message only once. */
    static const std::optional<LiveNoteRequest>& liveNoteOf (PendingRequest& request);
    /** T-132: true if the request renders warped clips and should wait for their stretched audio, or (T-133) for the
        tempo of a file. */
    bool shouldHold (PendingRequest& request);
    /** T-132: notes since when, and for which project, a request waits, unless it is noted already. */
    void startWait (PendingRequest& request, bool forJobs);
    /** T-132: after a client's own command replaced the project: its waiting requests are meant for the new one. */
    void expectCurrentProject (std::uint64_t client);
    /** T-127: sends live.ended for watches that ended, and lets the live timer run if there are any left. */
    void updateLiveWatches();
    /** T-127: whether the running command is live.getData, which changes nothing while its nested loop runs. */
    [[nodiscard]] bool isListening();
    /** Recording progress and level meters to all clients. */
    void sendMeters();
    /** T-149: samples.previewEnded to all clients. */
    void sendEndedPreviews();
    /** T-127: live data tick. */
    void sendLiveData();
    /** The command of a transport button. `stops`: playback ran when it was pressed (T-207). If the brake was
        quicker than the command, a play/pause button does not start playback again. */
    std::optional<std::string_view> commandFor (audio::TransportButton button, bool stops);
    /** T-190: runs the command of a transport button and broadcasts the result. */
    void runTransportButton (audio::TransportButton button, bool stops);
    void updateButtonLights();
    /** Broadcasts one project.changed per command whose gesture the engine closed (T-101). */
    void broadcastClosedGestures (const std::vector<std::string>& causes);
    /** Broadcasts one project.changed (with its reason) per change the engine made on its own (T-073, T-110). */
    void broadcastEngineChanges (const std::vector<commands::EngineChange>& changes);

    commands::CommandDispatcher& dispatcher;
    RpcServerOptions options;
    std::unique_ptr<WebSocketTransport> transport;

    struct PendingTotals
    {
        std::size_t count = 0;
        std::size_t bytes = 0;
    };

    std::mutex queueMutex;
    std::deque<PendingRequest> queue;                     // guarded by queueMutex
    std::map<std::uint64_t, PendingTotals> pendingTotals; // per client, guarded by queueMutex

    bool requestsWait = false; // T-132: for stretched audio, T-133: for a tempo; message thread only
    bool processing = false;   // message thread only
    bool interrupted = false;  // T-207: in runInterlude(); message thread only
    bool serving = false;      // T-207: in serveDuringCommand(); message thread only
    /** T-207: a client read details of the project while the running command was interrupted; if the command fails,
        that may be wrong, and nothing else would tell. */
    bool detailsRead = false;
    /** T-213: whose command runs now, if it changes something, and which: its own reads wait for it. */
    std::optional<std::pair<std::uint64_t, std::string>> runningChange; // message thread only
    std::vector<Output> outputs;                                        // T-213; message thread only
    std::vector<FinishedJob> finishedJobs;                              // T-213; message thread only
    std::shared_ptr<audio::PlaybackBrake> brake; // T-207; set by start(), before the network threads run
    std::uint64_t version = 0;                   // message thread only
    juce::TimedCallback liveTimer{[this] { sendLiveData(); }};
};
} // namespace vibe::rpc
