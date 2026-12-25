#pragma once

#include "vibe/schema/Commands.h"

#include <tracktion_engine/tracktion_engine.h>

#include <cstdint>
#include <functional>
#include <optional>
#include <string>

namespace vibe::model
{
/**
    Transport helpers on a tracktion::Edit (T-016): playhead, tempo, time signature and loop in beats.

    Time: a beat is always a quarter note (EngineHost makes Tracktion's beat length independent of the time
    signature), positions are reported rounded to beatReportResolution (Clips.h).

    Project state vs. playback state:
    - Tempo, time signature and loop are project state, saved with the Edit and changed through its
      UndoManager (undoable). The loop range is stored in beats (TRANSPORT properties loopStartProperty() /
      loopLengthProperty(), written with the UndoManager); Tracktion's loop points in seconds are derived from
      it (syncLoopTimes(), kept up to date by LoopTimeSync whenever the tempo map or the beats change, also on
      undo/redo). Tracktion writes its loop points without the UndoManager (e.g. when remapping the Edit after a
      tempo change), so they cannot be the undoable source of truth. Edits without the beat properties (from
      elsewhere) report Tracktion's loop points converted to beats.
    - Play state and playhead position are not project state: never recorded in the UndoManager.

    Message thread only.
*/

/** Shortest loop setLoop() accepts, in beats (a sixteenth note; long enough for Tracktion's 10 ms minimum at
    the maximum tempo of 999 BPM). */
inline constexpr double minLoopLengthBeats = 0.25;

/** The loop as reported by project.get / transport.get (beats, rounded). */
[[nodiscard]] schema::Loop loopOf (tracktion::Edit& edit);

/** The engine's current audio output device (transport.get audioOutput, T-091). No device open: empty name and
    type, 0 Hz / 0 samples, isNull true. */
[[nodiscard]] schema::AudioOutput audioOutputOf (tracktion::Engine& engine);

/** Full transport state as returned by transport.get. `playing` is isActuallyPlaying(). */
[[nodiscard]] schema::TransportState transportStateOf (tracktion::Edit& edit);

/** True if the Edit is really playing: Tracktion's transport is in play mode and its playback context's play
    head is running (or about to start). TransportControl::isPlaying() alone stays true when performPlay()
    refused to start (e.g. a loop shorter than 10 ms) or before Tracktion's transport timer notices that a
    playback-graph rebuild stopped the play head. Without an audio device the play head runs but receives no
    blocks, so the position does not move. */
[[nodiscard]] bool isActuallyPlaying (tracktion::Edit& edit);

/** Current playhead position in Edit time: the live play-head position while playing, else the transport's
    stored position. */
[[nodiscard]] tracktion::TimePosition playheadTime (tracktion::Edit& edit);

/** T-193: gives `edit` an up-to-date playback graph before playback starts, so that no rebuild follows the start: an
    audio block that meets a rebuild can be silent (Tracktion's node player skips the block while its threads are
    updated). Runs the rebuild that is pending after a change of the project. For a new context the graph is built once:
    left alone, Tracktion asks for a second build while it builds the first (its live MIDI nodes register with their
    tracks) and runs it from a timer 1 ms later. Message thread. */
void allocatePlaybackContext (tracktion::Edit& edit);

/** T-110: puts the playback context of `edit` (if any) in step with the audio device's stream time, as Tracktion means
    to when it creates a context (DeviceManager::addContext: the reference sample range of the next block starts
    one block after that block's device stream time; the input of a block is mapped to the timeline through it, so
    recordings and recorded MIDI are placed by it).

    Tracktion reads the stream time for that under its context lock, but the audio thread advances the stream time
    after releasing that lock. A context created while the audio thread is between the two (likely when the message
    thread waited for the lock, i.e. on a loaded machine) runs one block behind for its whole life: every take is
    then recorded one block early. This redoes the sync while holding the audio device's callback lock, so the
    audio thread is between blocks. It changes nothing for a context that is in step. Holds the callback lock only
    for a few assignments (no allocation, no waiting); Tracktion locks it the same way (DeviceManager::updateNumCPUs).
    Message thread. */
void syncPlaybackContextToDevice (tracktion::Edit& edit);

/** T-110: where TransportControl::performRecord() starts the play head of `edit` for a recording from `position` while
    stopped (loop and punch in/out off, as the Recorder records): `position`, snapped to 0 within 5 ms of it, and then,
    while Tracktion counts in (Edit::getNumCountInBeats(), set by ScopedCountIn), numCountInBeats + 0.5 beats before
    that. */
[[nodiscard]] tracktion::TimePosition recordPlayHeadStart (const tracktion::Edit& edit,
                                                           tracktion::TimePosition position);

/** T-104: where uninterrupted playback of `edit` started at `from` is `elapsed` later. Loop off: `from + elapsed`.
    Loop on: playback from a position inside the loop [start, end) wraps back to the loop start at the loop end, like
    Tracktion's play head. Playback from a position outside the loop (before its start, or at or past its end) starts
    at the loop start, as Tracktion's TransportControl::performPlay() does (it does not roll into the loop), and then
    wraps the same way. */
[[nodiscard]] tracktion::TimePosition continuedPlayheadTime (tracktion::Edit& edit, tracktion::TimePosition from,
                                                             tracktion::TimeDuration elapsed);

/** TRANSPORT ValueTree properties holding the loop start and length in beats. */
[[nodiscard]] const juce::Identifier& loopStartProperty();
[[nodiscard]] const juce::Identifier& loopLengthProperty();

/** Sets the loop (range in beats + enabled flag), recording the change in the Edit's UndoManager. Unchanged
    values record nothing. The caller validates the range. */
void setLoop (tracktion::Edit& edit, const schema::Loop& loop);

/** Sets Tracktion's loop points (seconds, not recorded) from the stored loop beats, if any. */
void syncLoopTimes (tracktion::Edit& edit);

/** T-198: gives the play head of `edit` the loop as it is now. Left alone, Tracktion does that only on every tenth tick
   of its transport timer (up to 200 ms later): until then playback stays in the old loop and a new position is clipped
   into it. The timer also moves the play head without the audio callback lock, so a block that runs meanwhile plays
   twice; here the lock is held, and the timer then finds nothing to do. Playback outside the new loop goes on at its
   start. Does nothing if the play head has the loop. Called by setLoop() and setPlayheadBeats(); for the caller after
   an undo, a redo or a rollback. Message thread. */
void applyLoopToPlayHead (tracktion::Edit& edit);

/** Sets the (single) tempo. Clips, automation, loop range and the playhead keep their beat positions (their
    times in seconds are remapped); everything that is project state is recorded in the UndoManager. */
void setTempo (tracktion::Edit& edit, double bpm);

/** Sets the (first) time signature, recorded in the UndoManager. Beat positions are unaffected. */
void setTimeSignature (tracktion::Edit& edit, int numerator, int denominator);

/** Moves the playhead to `beats` (also while playing). Not recorded in the UndoManager. */
void setPlayheadBeats (tracktion::Edit& edit, double beats);

/** Gives a new Edit its default loop (disabled, 0..16 beats) without recording undo actions. */
void initialiseDefaultLoop (tracktion::Edit& edit);

/** Keeps Tracktion's loop points (seconds) in step with the loop beats: calls syncLoopTimes() whenever the tempo
    sequence or the loop beats change (commands, undo, redo). Message thread only; destroy before the Edit. */
class LoopTimeSync final : private juce::ValueTree::Listener
{
public:
    explicit LoopTimeSync (tracktion::Edit& edit);
    ~LoopTimeSync() override;

    LoopTimeSync (const LoopTimeSync&) = delete;
    LoopTimeSync& operator= (const LoopTimeSync&) = delete;

private:
    void valueTreePropertyChanged (juce::ValueTree&, const juce::Identifier&) override;
    void valueTreeChildAdded (juce::ValueTree&, juce::ValueTree&) override;
    void valueTreeChildRemoved (juce::ValueTree&, juce::ValueTree&, int) override;

    tracktion::Edit& edit;
    juce::ValueTree tempoState;
    juce::ValueTree transportState;
};
} // namespace vibe::model

namespace vibe::model
{
/** T-116: how the last PlaybackController::record() start from a stopped transport went, for logs and test failure
    messages. The values after "play" are read under the audio callback lock once the play head runs. */
struct RecordStartReport
{
    bool fromStop = false;          ///< the transport was stopped (else: a punch-in while playing, nothing below)
    bool playHeadPlaced = false;    ///< placePlayHeadForRecord() posted the record start to the play head
    bool placeWaitTimedOut = false; ///< ... and the audio thread did not apply it within maxAudioThreadWaitMs
    double placeWaitMs = 0.0;
    bool startPostsGuarded = false;    ///< Tracktion's final start posts ran under the audio callback lock (T-116)
    double streamTimeAtRelease = -1.0; ///< Tracktion stream time (s) where the next block started when it was released
    bool playWaitTimedOut = false;     ///< the audio thread did not start the play head within maxAudioThreadWaitMs
    double playWaitMs = 0.0;
    bool playing = false;                 ///< the play head ran when the values below were read
    double streamTime = -1.0;             ///< Tracktion stream time (s) where the next block starts
    std::int64_t referenceStart = 0;      ///< the play head's reference sample range start
    std::int64_t playheadSample = 0;      ///< the play head's timeline position (samples) at referenceStart
    std::int64_t referenceSyncSample = 0; ///< the reference sample the play head was last synced (set) at
    std::int64_t playoutSyncSample = 0;   ///< the timeline sample it was synced to
    double sampleRate = 0.0;
    int blockSize = 0;

    /** Blocks from the release of the guard to the play head's last sync: 1 when Tracktion's start position was
        applied in the block that started the play head (the take is aligned), 0 when it was applied before it (the
        take would be one block early). Only meaningful when startPostsGuarded. */
    [[nodiscard]] double startSyncBlocks() const;
    /** referenceStart minus the stream time, in blocks: 0 when the playback context is in step with the device
        (T-110), -1 when it runs a block behind. */
    [[nodiscard]] double contextOffsetBlocks() const;
    [[nodiscard]] std::string describe() const;
};

/**
    Play/stop for one Edit, robust against Tracktion stopping the transport on its own.

    Tracktion's DeviceManager rebuilds the playback contexts when its MIDI device list changes (asynchronous
    rescans, e.g. after the first tracks are created) and TransportControl then stops a transport whose play
    head stopped (ADR-027). While play() is in effect, a timer (and every call to keepPlaying()) restarts such
    a transport from where it stopped.

    Only stops that nobody asked for are restarted. Playback ends (the play request is cleared) on:
    - stop();
    - a ScopedSuspend: engine code that needs the Edit detached from the device (offline render) suspends the
      controller; playback is stopped and does NOT resume afterwards (like an export in Ableton Live);
    - engine code that detaches the Edit from the device without a ScopedSuspend (Tracktion's
      Edit::ScopedRenderStatus during Renderer / EditRenderer / freeze, or freePlaybackContext()): the stop is
      treated as deliberate when the Edit is rendering or has no playback context;
    - reaching Tracktion's maximum Edit end;
    - maxConsecutiveRestarts restarts in a row that did not get the play head running (Tracktion refuses to
      play, e.g. a loop shorter than its 10 ms minimum); logged through juce::Logger.

    Limitation: Tracktion code that stops all transports for its own reasons while keeping the playback
    context (e.g. ProjectItem file operations, unused by Vibe DAW) is not recognised as deliberate.

    Message thread only. Must be destroyed before the Edit.
*/
class PlaybackController final : private juce::Timer, private tracktion::TransportControl::Listener
{
public:
    /** Most restarts in a row that may fail (play head still not running at the next check) before
        keepPlaying() gives up and clears the play request. At the timer interval of 20 ms this is ~200 ms. */
    static constexpr int maxConsecutiveRestarts = 10;

    /** Longest record() waits for the audio thread (each of its two waits; see record()). */
    static constexpr int maxAudioThreadWaitMs = 200;

    /**
        RAII: stops playback (clearing the play request, see stop()) and keeps the controller from starting or
        restarting the transport while it exists. play() is ignored meanwhile. Playback does not resume when
        the suspension ends. Nestable. Use around anything that detaches the Edit from the audio device, e.g.
        vibe::renderToWav (model::Project&, ...).
    */
    class ScopedSuspend final
    {
    public:
        explicit ScopedSuspend (PlaybackController& controllerToSuspend);
        ~ScopedSuspend();

        ScopedSuspend (const ScopedSuspend&) = delete;
        ScopedSuspend& operator= (const ScopedSuspend&) = delete;

    private:
        PlaybackController& controller;
    };

    explicit PlaybackController (tracktion::Edit& edit);
    ~PlaybackController() override;

    PlaybackController (const PlaybackController&) = delete;
    PlaybackController& operator= (const PlaybackController&) = delete;

    /** Starts playback from the current playhead position (no-op while playing; ignored while suspended). First waits
        a moment for compressed audio at that position (waitForCompressedAudio(), T-193).

        T-193: performPlay() starts the play head at once and then posts the position. An audio block between the two
        plays the start, and the next block, which applies the post, plays it again (with the loop on: the loop start
        first). So every start holds the audio callback lock around it, like record() (T-116): the audio thread is
        then between blocks. The playback graph is built before that, without the lock. */
    void play();

    /** T-193: waits a moment for compressed audio at `position` (CompressedAudio.h). play() and record() do it; before
        playFrom() it is for the caller. */
    void waitForCompressedAudio (tracktion::TimePosition position);
    /** The result of the latest of these waits: false if it ended before the audio was ready. */
    [[nodiscard]] bool wasCompressedAudioReady() const noexcept { return compressedAudioReady; }

    /** T-104: starts playback at `position` (if already playing, moves the play head there). With the loop on, a
        position inside the loop [start, end) is kept, also within the last 0.1 s before the loop end, where
        Tracktion's performPlay() would move it to the loop start; a position outside the loop starts at the loop
        start (Tracktion). While suspended only the position is set. Does not wait for compressed audio (T-193): the
        caller does that before it works out a position that depends on the time. `startBeats` (T-189): playback that
       goes on in another version keeps the start it had there (startBeats()) instead of starting anew. */
    void playFrom (tracktion::TimePosition position, std::optional<double> startBeats = std::nullopt);

    /** T-073: starts recording (tracktion::TransportControl::record; from the playhead after Tracktion's count-in when
        stopped, at once when playing) and keeps the transport running like play(). Ignored while suspended. Use
        model::Recorder (Recording.h), which prepares the inputs and the count-in.

        T-110: two races in Tracktion's record start depend on when the audio thread runs (Windows CI, loaded):
        - performRecord() posts the start position to the play head and waits for one audio block, but that block may
          have started before the post; the play head then starts from its old stopped position and maps the first
          input block to it, which puts the take one block early. Before record(), the play head is put where
          performRecord() starts it and the audio thread is waited for until it is there (placePlayHeadForRecord).
        - performRecord() only posts the play (the audio thread starts the play head at its next block); while the
          audio thread does that, the play head reports neither pending nor playing, and a transport timer (Tracktion's
          or keepPlaying()) running then takes it as stopped and ends the take. record() returns only after the audio
          thread has started the play head (waitForPostedPlay), so no timer runs in between.
        Both waits are bounded (maxAudioThreadWaitMs) and need no lock; a wait that times out is logged and noted in
        lastRecordStart(). If Tracktion refuses to record after the play head was placed (e.g. no input is armed any
        more), the play head goes back to the transport position, so Tracktion's transport timer (which copies the
        stopped play head into the position) does not move the playhead to the count-in start.

        T-116: at its end performRecord() posts the start position to the play head again and then the play. The
        audio thread starts a posted play at the beginning of a block and applies a posted position later in the
        same block (after the inputs took that block). Both in one block is what Tracktion's take placement relies
        on (the play head restarts from the start position once the first input block is mapped to it). If the
        position post lands while the audio thread is between those two points of a block, the position is applied
        in that block and the play only in the next one: the take is one block early (Windows CI). So from the
        first input's recordingAboutToStart() (inside performRecord(), after its wait for the audio thread) until
        record() returns, the audio callback lock is held: the audio thread is then between blocks while the posts
        are made, and its next block applies both. */
    void record();

    /** T-116: how the last record() from a stopped transport went (wait outcomes, stream time vs play head). */
    [[nodiscard]] const RecordStartReport& lastRecordStart() const noexcept { return recordStart; }

    /** Test only (T-116): called on the message thread at every recordingAboutToStart() of this Edit's transport,
        before record()'s guard takes the audio callback lock, so a test can stall the audio thread inside a block
        that the guard then has to wait for. Empty by default. */
    void setRecordStartHookForTesting (std::function<void (tracktion::InputDeviceInstance&)> hook)
    {
        recordStartHookForTesting = std::move (hook);
    }

    /** Stops playback; the playhead stays where playback stopped. This is transport.pause, and what engine code that
        needs playback out of the way uses (render, version switch, end of a take). */
    void stop();

    /** T-189, transport.stop: while running, stops playback and moves the playhead back to startBeats(); while not
        running (also after a pause), moves it to the song start. `wasRunning`: it ran until just now, but was stopped
        on behalf of the same request (the dispatcher finishes a take before the command runs). */
    void stopAndReturn (bool wasRunning);

    /** T-189: notes the playhead as the start of the playback about to begin; ignored while running. play() does it
        itself; model::Recorder does it for a take, whose start the count-in would otherwise hide. */
    void rememberStart();

    /** T-189: where the current (or last) playback started, in beats, so a tempo change does not move it: the playhead
        at the last play() or record start, or the loop start if Tracktion started there. Moving the playhead while
        playing does not change it. Not project state (no undo, not saved, does not make the project dirty). */
    [[nodiscard]] double startBeats() const noexcept { return playbackStartBeats; }

    /** True between play() and the end of playback (see the class comment). */
    [[nodiscard]] bool isPlayRequested() const noexcept { return playRequested; }

    /** True while a ScopedSuspend exists. */
    [[nodiscard]] bool isSuspended() const noexcept { return suspensions > 0; }

    /** If playback is requested but Tracktion stopped the play head without being asked to, starts it again.
        Ends the play request instead if the stop was deliberate (see the class comment). */
    void keepPlaying();

    /** How often keepPlaying() had to restart a transport Tracktion stopped (for tests and diagnostics). */
    [[nodiscard]] int restartCount() const noexcept { return restarts; }

private:
    /** T-116: holds the audio callback lock from the first recordingAboutToStart() inside record()'s
        TransportControl::record() until record() leaves it (see record()). */
    class RecordStartGuard;

    void timerCallback() override;
    void recordingAboutToStart (tracktion::InputDeviceInstance&, tracktion::EditItemID) override;
    /** Playback is requested or the transport runs. */
    [[nodiscard]] bool isRunning() const;
    void endPlayRequest();
    bool compressedAudioReady = true;
    /** play() and playFrom(). `keepPosition`: see keepLoopPosition(). */
    void begin (std::optional<tracktion::TimePosition> keepPosition);
    /** Starts the stopped transport under the audio callback lock (T-193, see play()). Its context is allocated. */
    void startTransport (std::optional<tracktion::TimePosition> keepPosition);
    /** After starting the transport: undoes Tracktion's jump to the loop start for a `position` in the loop. */
    void keepLoopPosition (tracktion::TimePosition position);
    /** record(), stopped: moves the play head (not the stored position) to where Tracktion will start it. False if
        there is no play head to move. */
    bool placePlayHeadForRecord();
    /** Posts `position` to the play head (not the stored position) and waits until the audio thread applied it.
        False if that wait timed out. */
    bool movePlayHeadTo (tracktion::TimePosition position);
    /** record(): until the audio thread has started the play head Tracktion posted. False if that wait timed out. */
    bool waitForPostedPlay();
    /** Polls `done` until it is true or maxAudioThreadWaitMs passed (returns at once without an audio device). False
        (and a log line naming `what`) if it timed out; `waitedMs` receives the time waited. */
    bool waitForAudioThread (const std::function<bool()>& done, const char* what, double* waitedMs = nullptr) const;
    /** record(): the play head and stream time once the play head runs (recordStart). */
    void noteRecordStartState();

    tracktion::Edit& edit;
    bool playRequested = false;
    double playbackStartBeats = 0.0; // startBeats()
    int suspensions = 0;
    int restarts = 0;
    int failedRestarts = 0; // consecutive restarts after which the play head was not running
    RecordStartReport recordStart;
    RecordStartGuard* recordStartGuard = nullptr; // set only while record() runs TransportControl::record()
    std::function<void (tracktion::InputDeviceInstance&)> recordStartHookForTesting;
};
} // namespace vibe::model
