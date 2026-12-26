#pragma once

#include "vibe/schema/Commands.h"

#include <tracktion_engine/tracktion_engine.h>

#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace vibe::model
{
class Project;

/**
    Recording (T-073, transport.record): takes from the armed tracks' inputs into new clips.

    Tracktion records (tracktion::TransportControl::record): it writes one file per recorded track while the
    transport runs, compensates the device's input + output latency (DeviceManager::getRecordAdjustmentMs) and the
    playback graph's latency, plays the count-in (wrapped in ScopedCountIn, ADR-100) and, when the transport stops,
    inserts a clip per recorded file. The Recorder then makes those clips Vibe clips:

    - Files: Tracktion writes `<audioRoot>/audio/recording_<n>.wav` (the WaveInputDevice's filename mask, set before
      every recording on every input device, also those of tracks armed only during the take (T-110); 32-bit float
      WAV at the device sample rate). When the take is finished, each file is hashed and
      moved into the project's audio store under its store name (`audio/<sha256>.wav`, AudioFiles.h), so a recorded
      file is handled exactly like an imported one: copied by project.save and autosave, kept for undo, never
      rewritten. A temporary file never becomes a clip source.
    - Clips: each audio clip Tracktion inserted is replaced by an audio clip with the stored file at the same time
      range (Tracktion's recorded range: from the take start to the stop), named "<track> Take <n>". It overwrites
      what the track had there (Tracktion's deleteRegion: clips are shortened, split or removed, as in Ableton Live's
      arrangement).
    - MIDI (T-074): Tracktion records the messages of a MIDI track's input (stamped with the Edit time of their
      stream time, moved one audio block later to match what was heard: midiRecordingAdjustment in Recording.cpp)
      and, when the take ends, makes a MIDI clip of the take range: a note held at the stop gets its note-off at the
      end of the take (where recording stopped: the end of the last block played; after transport.pause the
      playhead is there, T-194), a note held when the take started starts at the take start. The
      Recorder makes its device settings plain before every recording (prepareMidiInput: no merging into an
      existing clip, i.e. no overdub, no quantisation, no note-expression recording) and replaces Tracktion's clip
      by a Vibe MIDI clip with the same range, named like an audio take, holding only the notes (pitch, velocity,
      start, length) with Vibe note ids (Clips.h addNotes); it replaces what the track had in that range, like an
      audio take. A MIDI take without any note still becomes an (empty) clip, as in Ableton Live.
    - Notes so far (transport.recordingProgress): Tracktion pushes every message it records for a track into a
      lock-free FIFO (InputDeviceInstance::getRecordingNotes, 100 messages, written by the MIDI thread); the
      Recorder is its only reader and drains it on the message thread (a 50 Hz timer and every progress()), pairing
      note-ons with note-offs. If more than 100 messages arrive between two drains, the excess is missing from the
      progress (never from the clip).
    - Arming another track during the take punches it in (Tracktion's InputDeviceInstance::updateRecordingStatus,
      as in Ableton Live): it records from there and joins `trackIds`. Disarming a recording track does not stop it
      (TrackInputSync leaves recording inputs alone); it records until the take ends.
    - Undo: finishing a take changes the Edit through its UndoManager; the caller opens the transaction
      (CommandDispatcher: one step named transport.record), so one undo removes all clips of the take.
    - Crash recovery (T-108): when an audio take starts (and when a track is punched in), the Recorder reports its
      files (audioTakesInProgress, setTakesChangedCallback); autosave records them next to a recovery copy of the
      project (recovery::AutosaveManager::takesChanged), so after a crash the partial files are offered by
      recovery.list and recovery.restore turns them into takes (insertRecoveredTake). Nothing of this runs on the
      audio thread. MIDI takes in progress exist only in memory (Tracktion's recording context) and are lost.

    A take ends only through finishTake() in normal operation: the dispatcher calls it before every command that would
    make Tracktion end the recording (commands::commandEndsRecording) and when it is destroyed (clean engine shutdown,
    so the final autosave holds the take). If Tracktion stops the transport on its own between commands (e.g.
    TransportControl::restartAllTransports -> stopIfRecording), the Recorder opens an undo transaction named
    transport.record before Tracktion inserts its clips (recordingAboutToStop), converts them the same way, marks the
    step (SavePoint::stepAdded) and reports the change through takeUnannouncedChange(), which the dispatcher turns into
    a project.changed (cause transport.record, reason recordingStopped). If that happens inside a running command (a
    command missing from commandEndsRecording), the clips go into that command's undo step instead. A deferred start
    that fails (see start()) is reported the same way (reason recordStartFailed).

    Device-list rebuilds (T-110): when Tracktion rebuilds its MIDI or wave device lists (DeviceManager::
    applyNewMidiDeviceList / handleAsyncUpdate: a device plugged in, removed, enabled or disabled, or a MIDI output that
    fails to open and is disabled again), it releases every playback context's input instances
    (DeviceManager::clearAllContextDevices -> EditPlaybackContext::clearNodes), which stops their recordings with
    discardRecordings = true (the recorded files are deleted, no clip is made) while the transport still records, and
    stops the play head; the transport timer then stops the transport (recordingStopped). Nothing of the take can be
    kept. The Recorder notices the inputs stopping while the transport still records (recordingAboutToStop), makes no
    clip for it (not even an empty MIDI take), and reports it with reason devicesChanged, so clients learn that the
    take was lost and why. To make that rare, the Recorder pauses Tracktion's periodic MIDI hardware scan while a take
    runs (pauseMidiDeviceScan; Tracktion rebuilds on every MIDI hotplug the scan finds) and rescans right after it, and
    the EngineHost keeps Tracktion's MIDI outputs disabled (Vibe uses none; on Windows a failing
    "Microsoft GS Wavetable Synth" open made Tracktion rebuild once more, late, after start-up).

    Known limitation: with device input/output latency the clip ends that latency before the stop position (the last
    input + output latency of audio is never captured; Tracktion cuts the clip to the file length).

    Owned by model::Project; message thread only.
*/

/** Why transport.record did not start. */
enum class RecordRefusal
{
    nothingArmed, ///< no track is armed with an available input
    loopEnabled,  ///< the loop is on (loop recording is not supported)
    notStarted,   ///< Tracktion refused (e.g. no audio device)
};

struct RecordStartFailure
{
    RecordRefusal reason = RecordRefusal::notStarted;
    std::string message;
};

using WorkRunner = std::function<void (const std::function<void()>& work)>; // as in AudioFiles.h, which includes this

/** File name (without the `_<n>.wav` Tracktion appends) of a recording in progress in `<audioRoot>/audio/`. */
inline constexpr const char* recordingFilePrefix = "recording";

/** Bit depth of recorded WAV files (32 = IEEE float). */
inline constexpr int recordingBitDepth = 32;

/** T-108: an audio take in progress, as crash recovery records it (recovery::AutosaveManager::takesChanged). */
struct TakeInProgress
{
    std::string trackId;
    std::string trackName;
    tracktion::TimePosition start; ///< the track's punch-in time
    double startBeat = 0.0;        ///< `start` in beats (tempo map of the Edit at the take start)
    juce::File file;               ///< the WAV file Tracktion writes the take into
};

/** T-108: true if `file` has the name of a recording in progress (`audio/recording_<n>.wav`, see Recording.h): the
    only files crash recovery ever adopts or deletes as partial takes. */
[[nodiscard]] bool isRecordingFile (const juce::File& file);

/** T-108: the length in seconds of the audio a partial recording (a WAV file Tracktion was writing when the engine
    died) holds, counted from its file size (Tracktion's writer updates the header sizes only when it closes the
    file), or nothing if it is no WAV file with a fmt and a data chunk. Reads only. */
[[nodiscard]] std::optional<double> partialRecordingSeconds (const juce::File& file);

/** T-108: makes a partial recording a valid WAV file: sets the RIFF and data chunk sizes to the complete frames on
    disk and cuts off a partial last frame. False if it is no WAV file it can repair. */
[[nodiscard]] bool finishPartialRecording (const juce::File& file);

/** T-108: crash recovery: turns the partial recording `file` of the track `trackId`, started at `start`, into a take
    clip "<track> Take <n>" like a finished take (the file is repaired, moved into the project's audio store and the
    clip covers the recorded audio from `start`, replacing what the track has there). Changes the Edit through its
    UndoManager. Returns why it failed (the file then stays where it is). */
[[nodiscard]] std::optional<std::string> insertRecoveredTake (Project& project, std::string_view trackId,
                                                              tracktion::TimePosition start, const juce::File& file);

/** The notes of a recorded MIDI take (beats from the clip start) that its Vibe clip of `clipLengthBeats` keeps: notes
    with a positive length that start inside the clip. Tracktion keeps note-ons stamped up to 0.5 s after the take
    end (MidiInputDeviceInstanceBase::applyRecording's maxEndPos), which can only happen if the message thread lags
    behind the stop; such notes are dropped. */
[[nodiscard]] std::vector<schema::NoteInput> notesInsideTake (std::vector<schema::NoteInput> notes,
                                                              double clipLengthBeats);

class Recorder final : private tracktion::TransportControl::Listener, private juce::AsyncUpdater, private juce::Timer
{
public:
    explicit Recorder (Project& project);
    ~Recorder() override;

    Recorder (const Recorder&) = delete;
    Recorder& operator= (const Recorder&) = delete;

    /** Starts recording on every armed track with an available input (see transport.record). Stopped: from the
        playhead position, after the project's count-in; playing: at once. Nothing while already recording.

        Tracktion's record() itself runs from the message loop right after this returns (isActive() is already true):
        arm changes made just before (track.setArmed, and the assignment update start() applies) reach Tracktion's
        input instances through an asynchronous update of their own (InputDeviceInstance::updateRecordingStatus),
        which stops and restarts the recording of a changed track if it runs after record(): the take would be
        split. Posting record() behind those updates (the message queue is FIFO) keeps the take in one piece. */
    [[nodiscard]] std::optional<RecordStartFailure> start();

    /** Tests only: `hook` runs in the deferred start (see start()) right before Tracktion's record(), after the
        inputs were prepared, on the message thread. Lets a test make that record() fail at a known point: anything a
        test changes behind the command layer's back before the deferred start runs can be put back by updates the
        message loop runs first (e.g. TrackInputSync re-applying the arm flags after a device change). */
    void setBeforeDeferredRecordForTesting (std::function<void()> hook) { beforeDeferredRecord = std::move (hook); }

    /** True from start() until the take is finished (including the count-in). */
    [[nodiscard]] bool isActive() const;

    /** T-213: true from start() until the take is in the project, so also while a finished take is stored. This is what
        clients see as a recording in progress: who sees it end finds the clips. */
    [[nodiscard]] bool isTakePending() const { return isActive() || storingTake; }

    /** T-207: true from start() until Tracktion's record() ran, which it does from the message loop. */
    [[nodiscard]] bool isStartPending() const noexcept { return startPending; }

    /** Stops the transport and turns the recorded files into clips (see the class comment). Changes the Edit through
        its UndoManager in the caller's transaction. Nothing if not recording. */
    void finishTake (const WorkRunner& runFileWork = {});

    /** transport.get `recording`. */
    [[nodiscard]] schema::RecordingState state() const;

    /** The transport.recordingProgress notification; nothing while not recording. */
    [[nodiscard]] std::optional<schema::TransportRecordingProgressParams> progress();

    /** T-108: the audio takes Tracktion is writing now (nothing before its deferred record() ran, MIDI takes never:
        their notes are not on disk until the take ends). */
    [[nodiscard]] std::vector<TakeInProgress> audioTakesInProgress() const;

    /** T-108: `callback` runs (message thread) whenever audioTakesInProgress() changes: a take started (after
        Tracktion's deferred record()), a track was punched in, or the take ended (also inside a command, from
        finishTake()). The CommandDispatcher uses it to keep crash recovery's record of the take up to date. */
    void setTakesChangedCallback (std::function<void()> callback) { takesChanged = std::move (callback); }

    /** T-156: `callback` runs (message thread) when Tracktion ends a take on its own, before the Edit changes. What it
        returns is kept until the take's clips are in place. finishTake() does not call it: its caller knows. */
    void setTakeEndingCallback (std::function<std::shared_ptr<void>()> callback) { takeEnding = std::move (callback); }

    /** True if the recording track ids include `trackId` or a track in the group `trackId` (T-123; also during the
     * count-in / before Tracktion started). */
    [[nodiscard]] bool isRecordingTrack (const std::string& trackId) const;

    /** Why (once) the recording ended between commands without finishTake(): Tracktion ended the take on its own
        (recordingStopped: its clips are one undo step transport.record of their own; devicesChanged: a device-list
        rebuild discarded it) or the deferred start failed (recordStartFailed: nothing was recorded). Nothing if no
        such change happened. The dispatcher announces it as project.changed (CommandDispatcher::takeEngineChanges). */
    [[nodiscard]] std::optional<schema::ProjectChangeReason> takeUnannouncedChange() noexcept
    {
        return std::exchange (unannouncedChange, std::nullopt);
    }

    /** The dispatcher brackets every command with these: a take Tracktion ends inside a command stays in that
        command's undo transaction (no transaction of its own is opened). */
    void commandStarted() noexcept { ++runningCommands; }
    void commandEnded() noexcept { --runningCommands; }

private:
    struct RecordedClip
    {
        tracktion::EditItemID trackId;
        tracktion::Clip::Ptr clip;
    };

    /** A note of a MIDI take in progress (Edit times; no end while held). */
    struct LiveNote
    {
        int channel = 1;
        int pitch = 0;
        int velocity = 0;
        tracktion::TimePosition start;
        std::optional<tracktion::TimePosition> end;
    };

    using NoteFifo = choc::fifo::SingleReaderSingleWriterFIFO<juce::MidiMessage>;

    /** A recorded track: where its take starts (startTime, or later for a track armed during the take, which
        Tracktion punches in) and, for a MIDI input, the notes recorded so far. */
    struct Take
    {
        tracktion::EditItemID trackId;
        tracktion::TimePosition start;
        bool midi = false;
        std::shared_ptr<NoteFifo> fifo; ///< Tracktion's live notes of the take (MIDI only)
        std::vector<LiveNote> notes;
        std::vector<std::size_t> held; ///< indices into notes of the notes still held, oldest first
        juce::File file;               ///< the file Tracktion records into (audio only; T-108)
    };

    void notifyTakesChanged() const
    {
        if (takesChanged)
            takesChanged();
    }

    void recordingFinished (tracktion::InputDeviceInstance&, tracktion::EditItemID targetID,
                            const juce::ReferenceCountedArray<tracktion::Clip>& clips) override;
    void recordingStopped (tracktion::SyncPoint, bool discardRecordings) override;
    void recordingAboutToStart (tracktion::InputDeviceInstance&, tracktion::EditItemID targetID) override;
    void recordingAboutToStop (tracktion::InputDeviceInstance&, tracktion::EditItemID targetID) override;
    /** Puts a newly allocated playback context in step with the device stream time (syncPlaybackContextToDevice). */
    void playbackContextChanged() override;
    /** The deferred Tracktion record() (see start()). */
    void handleAsyncUpdate() override;
    /** Drains the MIDI takes' FIFOs while recording. */
    void timerCallback() override;

    /** Converts the clips Tracktion inserted (see the class comment). */
    void adoptRecordedClips (const WorkRunner& runFileWork = {});
    /** A take a device-list rebuild discarded: drops the clips Tracktion reported (removes any still in the Edit). */
    void discardRecordedClips();
    void adoptAudioClip (tracktion::WaveAudioClip& clip, const WorkRunner& runFileWork);
    void adoptMidiClip (tracktion::MidiClip& clip);
    /** An empty MIDI clip for each MIDI take Tracktion made no clip of (no message recorded). */
    void addEmptyMidiTakes (const std::vector<tracktion::EditItemID>& tracksWithClips);
    void drainMidiNotes();
    [[nodiscard]] std::vector<schema::RecordedNote> notesSoFar (const Take& take, tracktion::TimePosition now) const;
    void prepareInputs();
    /** Stops Tracktion's periodic MIDI hardware scan for the take (see the class comment); resumeMidiDeviceScan()
        restores the interval and rescans at once. */
    void pauseMidiDeviceScan();
    void resumeMidiDeviceScan();
    /** Ends the take Tracktion stopped on its own (recordingStopped) and sets unannouncedChange. */
    void takeEndedByEngine();
    /** Calls takeEnding, once per take. */
    void noteTakeEnding();
    [[nodiscard]] double startBeat() const;
    [[nodiscard]] double currentBeat() const;

    /** Also tells the playback brake (T-207), which must not stop the play head of a recording. */
    void setActive (bool isRecording);

    Project& project;
    bool active = false;
    bool startPending = false; ///< start() returned, Tracktion's record() not called yet
    bool finishing = false;
    bool storingTake = false;    ///< T-213: finishTake() makes clips of a take that has ended
    bool ownTransaction = false; ///< Tracktion ends the take on its own: its transport.record transaction is open
    /** Tracktion stopped the inputs' recordings while its transport still recorded (a device-list rebuild discarded
        the take, see the class comment). */
    bool discardedByEngine = false;
    std::function<void()> beforeDeferredRecord;        ///< setBeforeDeferredRecordForTesting()
    std::function<void()> takesChanged;                ///< setTakesChangedCallback()
    std::function<std::shared_ptr<void>()> takeEnding; ///< setTakeEndingCallback()
    std::shared_ptr<void> takeEndingGuard;             ///< what takeEnding returned, while the take ends
    bool inDeferredRecord = false;                     ///< Tracktion's record() runs (its punch-ins are the take start)
    /** Tracktion's MIDI scan interval before pauseMidiDeviceScan(), nothing while not paused. */
    std::optional<int> pausedMidiScanInterval;
    std::optional<schema::ProjectChangeReason> unannouncedChange; ///< see takeUnannouncedChange()
    int runningCommands = 0;                                      ///< see commandStarted()
    tracktion::TimePosition startTime;
    /** Added to the Edit times of the live notes (see midiRecordingAdjustment in Recording.cpp). */
    tracktion::TimeDuration liveNoteAdjustment;
    /** Where Tracktion ended the last take (the first recordingStopped), nothing if it discarded it. finishTake()
       leaves the playhead there (T-194). */
    std::optional<tracktion::TimePosition> stopTime;
    /** The recorded tracks, in project.get track order. */
    std::vector<Take> takes;
    std::vector<RecordedClip> recorded;
};
} // namespace vibe::model
