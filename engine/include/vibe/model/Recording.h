#pragma once

#include "vibe/schema/Commands.h"

#include <tracktion_engine/tracktion_engine.h>

#include <cstddef>
#include <memory>
#include <optional>
#include <string>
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
      every recording; 32-bit float WAV at the device sample rate). When the take is finished, each file is hashed and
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
      end of the take (where recording stopped: the end of the last block played, which transport.stop's frozen play
      head reports up to one block earlier), a note held when the take started starts at the take start. The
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

    A take ends only through finishTake() in normal operation: the dispatcher calls it before every command that would
    make Tracktion end the recording (commands::commandEndsRecording) and when it is destroyed (clean engine shutdown,
    so the final autosave holds the take). If Tracktion ends the take on its own between commands (it stops the
    transport, e.g. TransportControl::restartAllTransports -> stopIfRecording when the device lists are rebuilt on a
    hotplug), the Recorder opens an undo transaction named transport.record before Tracktion inserts its clips
    (recordingAboutToStop), converts them the same way, marks the step (SavePoint::stepAdded) and reports the change
    through takeUnannouncedChange(), which the dispatcher turns into a project.changed (cause transport.record). If
    that happens inside a running command (a command missing from commandEndsRecording), the clips go into that
    command's undo step instead. A deferred start that fails (see start()) is reported the same way.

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

/** File name (without the `_<n>.wav` Tracktion appends) of a recording in progress in `<audioRoot>/audio/`. */
inline constexpr const char* recordingFilePrefix = "recording";

/** Bit depth of recorded WAV files (32 = IEEE float). */
inline constexpr int recordingBitDepth = 32;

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

    /** True from start() until the take is finished (including the count-in). */
    [[nodiscard]] bool isActive() const;

    /** Stops the transport and turns the recorded files into clips (see the class comment). Changes the Edit through
        its UndoManager in the caller's transaction. Nothing if not recording. */
    void finishTake();

    /** transport.get `recording`. */
    [[nodiscard]] schema::RecordingState state() const;

    /** The transport.recordingProgress notification; nothing while not recording. */
    [[nodiscard]] std::optional<schema::TransportRecordingProgressParams> progress();

    /** True if the recording track ids include `trackId` (also during the count-in / before Tracktion started). */
    [[nodiscard]] bool isRecordingTrack (const std::string& trackId) const;

    /** True (once) if the recording ended between commands without finishTake(): Tracktion ended the take on its
        own (its clips are one undo step transport.record of their own) or the deferred start failed (nothing was
        recorded). The dispatcher announces it as project.changed (CommandDispatcher::takeEngineChanges). */
    [[nodiscard]] bool takeUnannouncedChange() noexcept { return std::exchange (unannouncedChange, false); }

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
    };

    void recordingFinished (tracktion::InputDeviceInstance&, tracktion::EditItemID targetID,
                            const juce::ReferenceCountedArray<tracktion::Clip>& clips) override;
    void recordingStopped (tracktion::SyncPoint, bool discardRecordings) override;
    void recordingAboutToStart (tracktion::InputDeviceInstance&, tracktion::EditItemID targetID) override;
    void recordingAboutToStop (tracktion::InputDeviceInstance&, tracktion::EditItemID targetID) override;
    /** The deferred Tracktion record() (see start()). */
    void handleAsyncUpdate() override;
    /** Drains the MIDI takes' FIFOs while recording. */
    void timerCallback() override;

    /** Converts the clips Tracktion inserted (see the class comment). */
    void adoptRecordedClips();
    void adoptAudioClip (tracktion::WaveAudioClip& clip);
    void adoptMidiClip (tracktion::MidiClip& clip);
    /** An empty MIDI clip for each MIDI take Tracktion made no clip of (no message recorded). */
    void addEmptyMidiTakes (const std::vector<tracktion::EditItemID>& tracksWithClips);
    void drainMidiNotes();
    [[nodiscard]] std::vector<schema::RecordedNote> notesSoFar (const Take& take, tracktion::TimePosition now) const;
    void prepareInputs();
    [[nodiscard]] double startBeat() const;
    [[nodiscard]] double currentBeat() const;

    Project& project;
    bool active = false;
    bool startPending = false; ///< start() returned, Tracktion's record() not called yet
    bool finishing = false;
    bool ownTransaction = false;    ///< Tracktion ends the take on its own: its transport.record transaction is open
    bool unannouncedChange = false; ///< see takeUnannouncedChange()
    int runningCommands = 0;        ///< see commandStarted()
    tracktion::TimePosition startTime;
    /** Added to the Edit times of the live notes (see midiRecordingAdjustment in Recording.cpp). */
    tracktion::TimeDuration liveNoteAdjustment;
    /** Where Tracktion ended the last take (recordingStopped), nothing if it discarded it. */
    std::optional<tracktion::TimePosition> stopTime;
    /** The recorded tracks, in project.get track order. */
    std::vector<Take> takes;
    std::vector<RecordedClip> recorded;
};
} // namespace vibe::model
