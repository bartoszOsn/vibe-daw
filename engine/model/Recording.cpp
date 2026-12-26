#include "vibe/model/Recording.h"

#include "vibe/EngineHost.h"
#include "vibe/audio/PlaybackBrake.h"
#include "vibe/model/AudioFiles.h"
#include "vibe/model/Clips.h"
#include "vibe/model/Metronome.h"
#include "vibe/model/Project.h"
#include "vibe/model/ProjectFile.h"
#include "vibe/model/TrackColours.h"
#include "vibe/model/TrackInputs.h"
#include "vibe/model/Tracks.h"
#include "vibe/model/Transport.h"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <string>
#include <tuple>

namespace vibe::model
{
namespace
{
/** Makes Tracktion record `device` the way Recording.h describes: 32-bit float WAV into `audioFolder`, every take
    kept (merge mode 0: Tracktion only adds clips; the Recorder replaces them), from the first sample (no trigger
    level). These are engine-wide device settings in Tracktion (persisted), so they are set before every recording. */
void prepareWaveInput (tracktion::WaveInputDevice& device, const juce::File& audioFolder)
{
    auto& formats = device.engine.getAudioFileFormatManager();
    device.setOutputFormat (formats.getWavFormat()->getFormatName());
    device.setBitDepth (recordingBitDepth);
    const auto overlay = tracktion::WaveInputDevice::getMergeModes()[0];
    if (device.getMergeMode() != overlay)
        device.setMergeMode (overlay);
    device.setRecordTriggerDb (-50.0f); // Tracktion: -50 dB or less records from the first sample
    device.setFilenameMask (audioFolder.getChildFile (recordingFilePrefix).getFullPathName());
}

/** Makes Tracktion record `device` the way Recording.h describes (T-074): every take a new clip (no merging into an
    existing clip, no take lanes; the Recorder replaces the clips), no quantisation, notes rather than note expression
    (MPE devices excepted: Tracktion always records those as expression), and the one-block timing correction
    (midiRecordingAdjustment). Engine-wide device settings in Tracktion, set before every recording. */
void prepareMidiInput (tracktion::MidiInputDevice& device, tracktion::TimeDuration adjustment)
{
    if (const auto ms = adjustment.inSeconds() * 1000.0; device.getManualAdjustmentMs() != ms)
        device.setManualAdjustmentMs (ms);
    device.recordingEnabled = true;
    device.mergeRecordings = false;
    device.replaceExistingClips = false;
    if (!device.isMPEDevice())
        device.recordToNoteAutomation = false;
    if (device.quantisation.isEnabled())
        device.quantisation.setType (tracktion::QuantisationType::getAvailableQuantiseTypes (false)[0]); // "none"
}

/** How much later than Tracktion stamps them recorded MIDI messages belong on the timeline: one audio block.
    Tracktion maps a message's stream time to the timeline with the play head's reference sample range, which runs one
    block ahead of the device manager's stream time (EditPlaybackContext::updateReferenceSampleRange starts each block
    at the end of the range set by resyncToGlobalStreamTime), so a note played while the output of timeline time T is
    heard would be recorded one block before T (measured with the test devices: exactly one block at 256 and 512
    samples; T-074 AC1). Tracktion adds the MIDI input's manual adjustment to every recorded message before it cuts
    the take to its range. */
tracktion::TimeDuration midiRecordingAdjustment (tracktion::Engine& engine)
{
    auto& devices = engine.getDeviceManager();
    return devices.getSampleRate() > 0.0
               ? tracktion::TimeDuration::fromSamples (devices.getBlockSize(), devices.getSampleRate())
               : tracktion::TimeDuration();
}

schema::ProjectChangeReason changeReason (schema::ProjectChangeReasonCode code)
{
    switch (code)
    {
    case schema::ProjectChangeReasonCode::devicesChanged:
        return {code, "The recording ended: the audio engine rebuilt its device lists during the take (an audio or "
                      "MIDI device was plugged in, removed or failed to open), which discards the take in progress, "
                      "so nothing of it was kept. Record again."};
    case schema::ProjectChangeReasonCode::recordingStopped:
        return {code, "The recording ended: the audio engine stopped the transport during the take. What was "
                      "recorded so far was kept as one undo step (transport.record)."};
    case schema::ProjectChangeReasonCode::recordStartFailed:
    case schema::ProjectChangeReasonCode::warpStateChanged: // not a recording's (T-132)
        break;
    }
    return {schema::ProjectChangeReasonCode::recordStartFailed,
            "The recording could not start: the audio engine refused to record (e.g. the audio device stopped). "
            "Nothing was recorded."};
}

double beatsAt (tracktion::Edit& edit, tracktion::TimePosition time)
{
    return roundBeats (edit.tempoSequence.toBeats (time).inBeats());
}

/** "<track> Take <n>", n one more than the highest take number of the track's clips (cut to the clip name limit). */
juce::String takeName (tracktion::AudioTrack& track)
{
    const auto prefix = track.getName() + " Take ";
    int highest = 0;
    for (auto* clip : track.getClips())
        if (clip->getName().startsWith (prefix))
            highest = std::max (highest, clip->getName().substring (prefix.length()).getIntValue());
    auto name = prefix + juce::String (highest + 1);
    if (name.length() > maxClipNameLength)
        name = name.substring (name.length() - maxClipNameLength);
    return clipNameProblem (name) ? juce::String ("Take ") + juce::String (highest + 1) : name;
}
/** Where the parts of a WAV file are (T-108). */
struct WavLayout
{
    std::int64_t dataSizeOffset = 0; ///< of the data chunk's size field
    std::int64_t dataStart = 0;      ///< first byte of the samples
    std::int64_t fileSize = 0;
    std::uint32_t riffSize = 0; ///< as the header says
    std::uint32_t dataSize = 0; ///< as the header says
    int blockAlign = 0;         ///< bytes per frame
    double sampleRate = 0.0;

    /** Bytes of complete frames on disk. */
    [[nodiscard]] std::int64_t completeDataBytes() const
    {
        return std::max<std::int64_t> (0, fileSize - dataStart) / blockAlign * blockAlign;
    }
};

/** The chunk layout of a RIFF/WAVE file up to its data chunk (JUCE's writer puts the data chunk last). */
std::optional<WavLayout> readWavLayout (const juce::File& file)
{
    juce::FileInputStream in (file);
    if (!in.openedOk())
        return std::nullopt;
    const auto readId = [&in]
    {
        char id[4] = {};
        return in.read (id, 4) == 4 ? std::string (id, 4) : std::string{};
    };
    WavLayout layout;
    layout.fileSize = in.getTotalLength();
    if (readId() != "RIFF")
        return std::nullopt;
    layout.riffSize = static_cast<std::uint32_t> (in.readInt());
    if (readId() != "WAVE")
        return std::nullopt;
    while (in.getPosition() + 8 <= layout.fileSize)
    {
        const auto id = readId();
        const auto size = static_cast<std::uint32_t> (in.readInt());
        const auto start = in.getPosition();
        if (id == "fmt ")
        {
            if (size < 16)
                return std::nullopt;
            in.readShort(); // format tag
            in.readShort(); // channels
            layout.sampleRate = static_cast<double> (static_cast<std::uint32_t> (in.readInt()));
            in.readInt(); // bytes per second
            layout.blockAlign = static_cast<std::uint16_t> (in.readShort());
        }
        else if (id == "data")
        {
            if (layout.blockAlign <= 0 || layout.sampleRate <= 0.0)
                return std::nullopt;
            layout.dataSizeOffset = start - 4;
            layout.dataStart = start;
            layout.dataSize = size;
            return layout;
        }
        const auto next = start + static_cast<std::int64_t> (size) + (size & 1u);
        if (next > layout.fileSize || !in.setPosition (next))
            break;
    }
    return std::nullopt;
}
} // namespace

bool isRecordingFile (const juce::File& file)
{
    const auto name = file.getFileName();
    const auto prefix = juce::String (recordingFilePrefix) + "_";
    return file.getParentDirectory().getFileName() == projectFiles::audioFolderName && name.startsWith (prefix) &&
           name.endsWithIgnoreCase (".wav") &&
           name.substring (prefix.length(), name.length() - 4).containsOnly ("0123456789") &&
           name.length() > prefix.length() + 4;
}

std::optional<double> partialRecordingSeconds (const juce::File& file)
{
    const auto layout = readWavLayout (file);
    if (!layout)
        return std::nullopt;
    return static_cast<double> (layout->completeDataBytes() / layout->blockAlign) / layout->sampleRate;
}

bool finishPartialRecording (const juce::File& file)
{
    const auto layout = readWavLayout (file);
    if (!layout)
        return false;
    const auto dataBytes = layout->completeDataBytes();
    const auto riffSize = layout->dataStart + dataBytes - 8;
    if (riffSize > std::numeric_limits<std::uint32_t>::max())
        return false; // more than 4 GB: would need RF64 (a take of several hours)
    if (layout->dataSize == dataBytes && layout->riffSize == riffSize &&
        layout->fileSize == layout->dataStart + dataBytes)
        return true; // complete already

    juce::FileOutputStream out (file); // positioned at the end; nothing is truncated on opening
    if (!out.openedOk() || !out.setPosition (4) || !out.writeInt (static_cast<int> (riffSize)) ||
        !out.setPosition (layout->dataSizeOffset) || !out.writeInt (static_cast<int> (dataBytes)))
        return false;
    out.flush();
    if (!out.setPosition (layout->dataStart + dataBytes) || out.truncate().failed())
        return false;
    out.flush();
    return !out.getStatus().failed();
}

std::optional<std::string> insertRecoveredTake (Project& project, std::string_view trackId,
                                                tracktion::TimePosition start, const juce::File& file)
{
    JUCE_ASSERT_MESSAGE_THREAD
    auto* track = findAudioTrack (project.edit(), trackId);
    if (track == nullptr)
        return "the recorded track is not in the recovered project";
    if (!file.existsAsFile())
        return "the recorded file is gone: " + file.getFullPathName().toStdString();
    if (!finishPartialRecording (file))
        return "the recorded file is no WAV file that can be repaired: " + file.getFullPathName().toStdString();
    auto stored = storeRecordedAudioFile (project, file);
    if (const auto* problem = std::get_if<AudioFileFailure> (&stored))
        return problem->message;
    const auto& audio = std::get<StoredAudioFile> (stored);
    const tracktion::TimeRange range (start,
                                      start + tracktion::TimeDuration::fromSeconds (audio.info.lengthInSeconds()));
    if (insertRecordedAudioClip (*track, takeName (*track), audio, range) == nullptr)
        return "Tracktion did not insert the clip";
    return std::nullopt;
}

Recorder::Recorder (Project& owner)
    : project (owner)
{
    project.edit().getTransport().addListener (this);
}

Recorder::~Recorder()
{
    stopTimer();
    cancelPendingUpdate();
    setActive (false);
    resumeMidiDeviceScan();
    auto& transport = project.edit().getTransport();
    transport.removeListener (this);
    // The dispatcher finishes a take before the project goes (commands, ~CommandDispatcher); this is only reachable
    // without it (tests that destroy a project directly): the take is discarded.
    if (transport.isRecording())
        transport.stop (true, false);
}

bool Recorder::isActive() const
{
    return active && (startPending || project.edit().getTransport().isRecording());
}

std::optional<RecordStartFailure> Recorder::start()
{
    JUCE_ASSERT_MESSAGE_THREAD
    auto& edit = project.edit();
    auto& transport = edit.getTransport();
    if (isActive())
        return std::nullopt;

    if (transport.looping.get())
        return RecordStartFailure{RecordRefusal::loopEnabled,
                                  "Recording with the loop on is not supported; turn the loop off first "
                                  "(transport.setLoop enabled false)"};

    project.inputs().apply(); // Tracktion's assignments and arm flags as the tracks have them now

    std::vector<tracktion::InputDevice*> devices;
    for (auto* track : arrangementTracks (edit))
        if (isTrackArmed (*track))
            if (auto* device = findInputDevice (*track))
                devices.push_back (device);

    if (devices.empty())
        return RecordStartFailure{RecordRefusal::nothingArmed,
                                  "No track is armed with an available input: give a track an input "
                                  "(track.setInput) and arm it (track.setArmed) first"};

    if (const auto created = project.audioRoot().getChildFile (projectFiles::audioFolderName).createDirectory();
        created.failed())
        return RecordStartFailure{RecordRefusal::notStarted,
                                  "Cannot create the audio folder: " + created.getErrorMessage().toStdString()};

    if (edit.engine.getDeviceManager().deviceManager.getCurrentAudioDevice() == nullptr || !edit.shouldPlay())
        return RecordStartFailure{RecordRefusal::notStarted, "No audio device is open to record from"};

    recorded.clear();
    stopTime.reset();
    discardedByEngine = false;
    startTime = playheadTime (edit);
    takes.clear();
    for (auto* track : arrangementTracks (edit))
        if (isTrackArmed (*track))
            if (auto* device = findInputDevice (*track))
                takes.push_back ({track->itemID, startTime, device->isMidi(), nullptr, {}});
    project.playback().rememberStart(); // T-189: transport.stop returns to the take start, not the count-in
    setActive (true);
    startPending = true;
    triggerAsyncUpdate(); // record() behind Tracktion's pending input updates (see the header)
    return std::nullopt;
}

void Recorder::setActive (bool isRecording)
{
    active = isRecording;
    if (const auto brake = playbackBrake (project.edit().engine); brake != nullptr && isRecording) // T-207
        brake->playbackRequested();
}

void Recorder::handleAsyncUpdate()
{
    JUCE_ASSERT_MESSAGE_THREAD
    if (!startPending)
        return;
    startPending = false;

    auto& edit = project.edit();
    auto& transport = edit.getTransport();
    prepareInputs(); // now: the project may have been saved (its audio folder moved) since start()
    takes.clear();   // filled again by recordingAboutToStart()
    pauseMidiDeviceScan();
    // The take is placed through the context's stream-time mapping: make sure it is not a block off (T-110).
    syncPlaybackContextToDevice (edit);
    {
        const ScopedCountIn countIn (edit); // ADR-100: Tracktion's count-in mode only around record()
        if (beforeDeferredRecord)
            beforeDeferredRecord();
        const juce::ScopedValueSetter<bool> starting (inDeferredRecord, true);
        project.playback().record();
    }

    auto* context = transport.getCurrentPlaybackContext();
    if (!transport.isRecording() || context == nullptr)
    {
        juce::Logger::writeToLog ("Vibe DAW: the engine could not start recording");
        setActive (false);
        takes.clear();
        project.playback().stop();
        resumeMidiDeviceScan();
        // Clients learn that recording.active is false (transport.record schema).
        unannouncedChange = changeReason (schema::ProjectChangeReasonCode::recordStartFailed);
        return;
    }

    // The take start: the punch-in time of Tracktion's recording contexts.
    if (!takes.empty())
        startTime = takes.front().start;
    for (auto& take : takes)
        take.start = startTime;
    // The notes so far get the correction Tracktion applies to the take (MidiInputDeviceInstanceBase::applyRecording).
    liveNoteAdjustment = midiRecordingAdjustment (edit.engine) -
                         tracktion::TimeDuration::fromSamples (context->getLatencySamples(),
                                                               edit.engine.getDeviceManager().getSampleRate());
    startTimerHz (50);
    notifyTakesChanged(); // T-108: crash recovery records the take's files
}

void Recorder::timerCallback()
{
    if (!isActive())
    {
        stopTimer();
        return;
    }
    drainMidiNotes();
}

void Recorder::prepareInputs()
{
    auto& edit = project.edit();
    const auto audioFolder = project.audioRoot().getChildFile (projectFiles::audioFolderName);
    if (const auto created = audioFolder.createDirectory(); created.failed())
        juce::Logger::writeToLog ("Vibe DAW: cannot create the audio folder " + audioFolder.getFullPathName());
    // Every input device, not only those of the tracks armed now: a track armed during the take is punched in by
    // Tracktion on its own (T-110: an unprepared device recorded with Tracktion's defaults, 24-bit, into a file named
    // after Tracktion's default mask in the process's working folder).
    auto& devices = edit.engine.getDeviceManager();
    for (int i = 0; i < devices.getNumWaveInDevices(); ++i)
        if (auto* wave = devices.getWaveInDevice (i))
            prepareWaveInput (*wave, audioFolder);
    const auto midiAdjustment = midiRecordingAdjustment (edit.engine);
    for (const auto& midi : devices.getMidiInDevices())
        if (midi != nullptr)
            prepareMidiInput (*midi, midiAdjustment);
}

void Recorder::playbackContextChanged()
{
    // Also a context Tracktion creates itself (e.g. TransportControl::performRecord, restartAllTransports).
    syncPlaybackContextToDevice (project.edit());
}

void Recorder::recordingAboutToStart (tracktion::InputDeviceInstance& instance, tracktion::EditItemID targetID)
{
    // At record() and for tracks punched in later (armed during the take). Kept in project.get track order.
    const auto punchIn = instance.getPunchInTime (targetID);
    for (const auto& take : takes)
        if (take.trackId == targetID)
            return;
    const bool midi = instance.owner.isMidi();
    // Tracktion has stored the recording context before it calls this, so its live-note FIFO (MIDI) and its file
    // (audio) exist.
    takes.push_back ({targetID,
                      punchIn,
                      midi,
                      midi ? instance.getRecordingNotes (targetID) : nullptr,
                      {},
                      {},
                      midi ? juce::File{} : instance.getRecordingFile (targetID)});
    std::vector<Take> ordered;
    for (auto* track : arrangementTracks (project.edit()))
        for (auto& take : takes)
            if (take.trackId == track->itemID)
                ordered.push_back (std::move (take));
    takes = std::move (ordered);
    if (!inDeferredRecord && active)
        notifyTakesChanged(); // a punch-in during the take (the take start reports its own)
}

void Recorder::recordingAboutToStop (tracktion::InputDeviceInstance&, tracktion::EditItemID)
{
    // An input stops while the transport still records: Tracktion releases the inputs for a device-list rebuild and
    // discards their recordings (see the header); the Recorder never punches a track out during a take.
    if (active && !finishing && project.edit().getTransport().isRecording())
        discardedByEngine = true;
    if (active && !finishing && !project.edit().getTransport().isRecording())
        noteTakeEnding(); // also inside a command: it need not be one that expects a take to end
    // Before Tracktion inserts the clips of a take it ends on its own (the transport stopped: not a single input
    // punched out while the take goes on): they go into a transport.record step of their own (see the header).
    if (finishing || !active || ownTransaction || runningCommands > 0 || project.edit().getTransport().isRecording())
        return;
    project.undoManager().beginNewTransaction (juce::String (std::string (schema::commands::TransportRecord::name)));
    ownTransaction = true;
}

void Recorder::finishTake (const WorkRunner& runFileWork)
{
    JUCE_ASSERT_MESSAGE_THREAD
    if (!active)
        return;
    if (startPending)
    {
        // Stopped before Tracktion started: nothing was recorded.
        cancelPendingUpdate();
        startPending = false;
        setActive (false);
        project.playback().stop();
        return;
    }

    stopTimer();
    // T-213: others are served while a file is hashed; they must not see the recording as over without its clips.
    const juce::ScopedValueSetter<bool> storing (storingTake, true);
    {
        const juce::ScopedValueSetter<bool> stopping (finishing, true);
        // Tracktion stops the recording synchronously: recordingFinished() per track, then recordingStopped().
        project.playback().stop();
    }
    setActive (false);
    resumeMidiDeviceScan();
    // A device-list rebuild discarded the take just before this stop (between Tracktion's clearNodes and its
    // transport timer, T-110 review): nothing of it is kept, not even an empty MIDI take, and clients learn why.
    if (std::exchange (discardedByEngine, false))
    {
        discardRecordedClips();
        stopTime.reset();
        unannouncedChange = changeReason (schema::ProjectChangeReasonCode::devicesChanged);
    }
    else
    {
        // T-194: the play head stays at the end of the take. Tracktion stops it only after it has finished the files
        // and clips, so it ran past the end by however long that took.
        if (stopTime.has_value())
            project.edit().getTransport().setPosition (*stopTime);
        adoptRecordedClips (runFileWork);
    }
    project.inputs().apply(); // input changes Tracktion refused while recording
    notifyTakesChanged();     // T-108: the files are clips (or gone) now
}

void Recorder::recordingFinished (tracktion::InputDeviceInstance&, tracktion::EditItemID targetID,
                                  const juce::ReferenceCountedArray<tracktion::Clip>& clips)
{
    for (auto* clip : clips)
        if (clip != nullptr)
            recorded.push_back ({targetID, clip});
}

void Recorder::recordingStopped (tracktion::SyncPoint syncPoint, bool discardRecordings)
{
    // Tracktion calls this twice when it stops on its own (clearPlayingFlags() -> performStopRecording(), then
    // performStop()); the second call, and any call without a take of ours, changes nothing.
    if (!active)
        return;
    // Where Tracktion ended the recorded ranges (performStopRecording(), the first of the two calls). The sync point of
    // the second call is later by the time Tracktion took to finish the files and clips (T-194).
    if (finishing && stopTime.has_value())
        return;
    stopTime = discardRecordings ? std::nullopt : std::optional (syncPoint.unloopedTime);
    if (finishing)
        return; // finishTake() continues
    takeEndedByEngine();
}

void Recorder::noteTakeEnding()
{
    if (takeEnding && takeEndingGuard == nullptr)
        takeEndingGuard = takeEnding();
}

void Recorder::takeEndedByEngine()
{
    // Tracktion ended the recording on its own (see the class comment).
    noteTakeEnding(); // if no input was recording any more
    const auto guard = std::exchange (takeEndingGuard, nullptr);
    stopTimer();
    setActive (false);
    resumeMidiDeviceScan();
    const bool discarded = std::exchange (discardedByEngine, false);
    if (discarded)
        discardRecordedClips(); // Tracktion deleted the files and made no clip: no take to adopt, not even an empty one
    else
        adoptRecordedClips();
    notifyTakesChanged(); // T-108: the files are clips (or gone) now
    const bool ownStep = std::exchange (ownTransaction, false);
    // A discarded take is announced even inside a running command: that command's project.changed cannot say why.
    if (runningCommands > 0 && !discarded)
        return; // the running command's undo step and project.changed cover it
    if (runningCommands == 0)
    {
        project.inputs().apply();
        project.settlePendingChanges();
        if (ownStep && project.undoManager().getNumActionsInCurrentTransaction() > 0)
            project.savePoint().stepAdded();
    }
    unannouncedChange = changeReason (discarded ? schema::ProjectChangeReasonCode::devicesChanged
                                                : schema::ProjectChangeReasonCode::recordingStopped);
}

void Recorder::pauseMidiDeviceScan()
{
    auto& devices = project.edit().engine.getDeviceManager();
    const auto interval = devices.getMidiDeviceScanIntervalSeconds();
    if (pausedMidiScanInterval.has_value() || interval == 0)
        return;
    pausedMidiScanInterval = interval;
    devices.setMidiDeviceScanIntervalSeconds (0); // stops Tracktion's MIDI check timer (and a rescan it had pending)
    // Tracktion also stores the interval: the stored setting stays (only this engine's scan pauses, also if it
    // crashes).
    project.edit().engine.getPropertyStorage().setProperty (tracktion::SettingID::midiScanIntervalSeconds, interval);
}

void Recorder::resumeMidiDeviceScan()
{
    if (!pausedMidiScanInterval.has_value())
        return;
    const auto interval = *std::exchange (pausedMidiScanInterval, std::nullopt);
    auto& engine = project.edit().engine;
    // The stored interval, unless Tracktion changed it meanwhile (it turns the scan off when scanning is slow).
    const int stored =
        engine.getPropertyStorage().getProperty (tracktion::SettingID::midiScanIntervalSeconds, interval);
    engine.getDeviceManager().setMidiDeviceScanIntervalSeconds (stored);
    engine.getDeviceManager().rescanMidiDeviceList(); // devices plugged in or out during the take (5 ms from now)
}

void Recorder::discardRecordedClips()
{
    // Normally empty: a rebuild discards every recording. Only a clip Tracktion made before it in the same take (an
    // input stopped without discarding, which TrackInputSync never does during a take) would be left: it would be a
    // raw Tracktion clip on a temporary file, outside the take's conversion, so it goes too.
    auto clips = std::move (recorded);
    recorded.clear();
    auto& edit = project.edit();
    for (auto& entry : clips)
    {
        if (entry.clip == nullptr || !entry.clip->getParent())
            continue;
        jassertfalse; // not reachable today (see above)
        juce::File file;
        if (auto* wave = dynamic_cast<tracktion::WaveAudioClip*> (entry.clip.get()))
            file = wave->getOriginalFile();
        entry.clip->removeFromParent();
        if (file != juce::File())
        {
            edit.engine.getAudioFileManager().releaseFile (tracktion::AudioFile (edit.engine, file));
            file.deleteFile();
        }
    }
}

void Recorder::adoptRecordedClips (const WorkRunner& runFileWork)
{
    auto clips = std::move (recorded);
    recorded.clear();
    std::vector<tracktion::EditItemID> midiClipTracks;
    for (auto& entry : clips)
    {
        if (entry.clip == nullptr || !entry.clip->getParent())
            continue;
        if (auto* wave = dynamic_cast<tracktion::WaveAudioClip*> (entry.clip.get()))
            adoptAudioClip (*wave, runFileWork);
        else if (auto* midi = dynamic_cast<tracktion::MidiClip*> (entry.clip.get()))
        {
            midiClipTracks.push_back (entry.trackId);
            adoptMidiClip (*midi);
        }
    }
    addEmptyMidiTakes (midiClipTracks);
}

void Recorder::adoptMidiClip (tracktion::MidiClip& clip)
{
    const tracktion::Clip::Ptr keepAlive (&clip);
    auto* track = trackOf (clip);
    if (track == nullptr)
        return;
    const auto range = clip.getPosition().time;

    // Only the notes, in beats from the clip start (Tracktion's clip starts at the take start, offset 0).
    std::vector<schema::NoteInput> notes;
    for (const auto* note : clip.getSequence().getNotes())
    {
        schema::NoteInput input;
        input.pitch = note->getNoteNumber();
        input.start = std::max (0.0, roundBeats (note->getStartBeat().inBeats()));
        input.length = roundBeats (note->getLengthBeats().inBeats());
        input.velocity = std::clamp (note->getVelocity(), 1, 127);
        notes.push_back (input);
    }
    const auto lengthBeats = beatsAt (project.edit(), range.getEnd()) - beatsAt (project.edit(), range.getStart());
    notes = notesInsideTake (std::move (notes), lengthBeats);

    clip.removeFromParent();
    track->deleteRegion (range, nullptr); // the take replaces what was there (as audio takes do)
    const auto vibeClip = tracktion::insertMIDIClip (*track, takeName (*track), range);
    if (vibeClip == nullptr)
    {
        juce::Logger::writeToLog ("Vibe DAW: Tracktion did not insert the clip of a recorded MIDI take");
        return;
    }
    useTrackColour (*vibeClip); // T-124
    addNotes (*vibeClip, notes);
}

std::vector<schema::NoteInput> notesInsideTake (std::vector<schema::NoteInput> notes, double clipLengthBeats)
{
    std::erase_if (notes, [clipLengthBeats] (const schema::NoteInput& note)
                   { return note.length <= 0.0 || note.start >= clipLengthBeats; });
    return notes;
}

void Recorder::addEmptyMidiTakes (const std::vector<tracktion::EditItemID>& tracksWithClips)
{
    if (!stopTime)
        return; // discarded (transport.stop with discardRecordings; a device-list rebuild: takeEndedByEngine)
    auto& edit = project.edit();
    for (const auto& take : takes)
    {
        if (!take.midi ||
            std::find (tracksWithClips.begin(), tracksWithClips.end(), take.trackId) != tracksWithClips.end())
            continue;
        auto* track = tracktion::findAudioTrackForID (edit, take.trackId);
        if (track == nullptr || beatsAt (edit, *stopTime) - beatsAt (edit, take.start) <= minClipLengthBeats)
            continue;
        const tracktion::TimeRange range (take.start, *stopTime);
        track->deleteRegion (range, nullptr);
        if (const auto clip = tracktion::insertMIDIClip (*track, takeName (*track), range))
            useTrackColour (*clip); // T-124
        else
            juce::Logger::writeToLog ("Vibe DAW: Tracktion did not insert the clip of a recorded MIDI take");
    }
}

void Recorder::drainMidiNotes()
{
    for (auto& take : takes)
    {
        if (take.fifo == nullptr)
            continue;
        juce::MidiMessage message;
        while (take.fifo->pop (message))
        {
            const auto time = tracktion::TimePosition::fromSeconds (message.getTimeStamp()) + liveNoteAdjustment;
            if (message.isNoteOn())
            {
                take.held.push_back (take.notes.size());
                take.notes.push_back ({message.getChannel(), message.getNoteNumber(), message.getVelocity(), time, {}});
            }
            else if (message.isNoteOff())
            {
                // The earliest held note of this key ends (juce::MidiMessageSequence::updateMatchedPairs pairs so).
                // Only the held notes are searched, so a note-off costs O(keys down), not O(notes in the take).
                const auto held = std::find_if (take.held.begin(), take.held.end(),
                                                [&] (std::size_t index)
                                                {
                                                    const auto& note = take.notes[index];
                                                    return note.channel == message.getChannel() &&
                                                           note.pitch == message.getNoteNumber();
                                                });
                if (held != take.held.end())
                {
                    auto& note = take.notes[*held];
                    note.end = std::max (time, note.start);
                    take.held.erase (held);
                }
            }
        }
    }
}

std::vector<schema::RecordedNote> Recorder::notesSoFar (const Take& take, tracktion::TimePosition now) const
{
    auto& edit = project.edit();
    const auto takeStart = edit.tempoSequence.toBeats (take.start).inBeats();
    std::vector<schema::RecordedNote> result;
    for (const auto& note : take.notes)
    {
        const auto end = note.end.value_or (std::max (now, note.start));
        if (end <= take.start)
            continue; // ended before the take started (count-in): Tracktion does not keep it either
        const auto start = std::max (note.start, take.start);
        const auto startBeats = edit.tempoSequence.toBeats (start).inBeats();
        schema::RecordedNote out;
        out.pitch = note.pitch;
        out.start = std::max (0.0, roundBeats (startBeats - takeStart));
        out.length = std::max (0.0, roundBeats (edit.tempoSequence.toBeats (end).inBeats() - startBeats));
        out.velocity = std::clamp (note.velocity, 1, 127);
        out.held = !note.end.has_value();
        result.push_back (out);
    }
    std::stable_sort (result.begin(), result.end(), [] (const schema::RecordedNote& a, const schema::RecordedNote& b)
                      { return std::tie (a.start, a.pitch) < std::tie (b.start, b.pitch); });
    return result;
}

void Recorder::adoptAudioClip (tracktion::WaveAudioClip& clip, const WorkRunner& runFileWork)
{
    auto& edit = project.edit();
    auto* track = trackOf (clip);
    const auto file = clip.getOriginalFile();
    const auto range = clip.getPosition().time;
    if (track == nullptr)
        return;

    clip.removeFromParent();
    // Release Tracktion's readers of the file before it moves (Windows does not rename open files).
    edit.engine.getAudioFileManager().releaseFile (tracktion::AudioFile (edit.engine, file));

    auto stored = storeRecordedAudioFile (project, file, runFileWork);
    if (const auto* problem = std::get_if<AudioFileFailure> (&stored))
    {
        juce::Logger::writeToLog ("Vibe DAW: a recorded take could not be stored and is lost: " + problem->message);
        file.deleteFile();
        return;
    }
    if (insertRecordedAudioClip (*track, takeName (*track), std::get<StoredAudioFile> (stored), range) == nullptr)
        juce::Logger::writeToLog ("Vibe DAW: Tracktion did not insert the clip of a recorded take");
}

double Recorder::startBeat() const
{
    return beatsAt (project.edit(), startTime);
}

double Recorder::currentBeat() const
{
    return beatsAt (project.edit(), playheadTime (project.edit()));
}

std::vector<TakeInProgress> Recorder::audioTakesInProgress() const
{
    std::vector<TakeInProgress> result;
    if (!active || startPending)
        return result;
    auto& edit = project.edit();
    for (const auto& take : takes)
    {
        if (take.midi || take.file == juce::File{})
            continue;
        auto* track = tracktion::findAudioTrackForID (edit, take.trackId);
        result.push_back ({take.trackId.toString().toStdString(),
                           track != nullptr ? track->getName().toStdString() : std::string{}, take.start,
                           edit.tempoSequence.toBeats (take.start).inBeats(), take.file});
    }
    return result;
}

bool Recorder::isRecordingTrack (const std::string& trackId) const
{
    if (!isActive())
        return false;
    const auto* wanted = findTrack (project.edit(), trackId);
    return std::any_of (takes.begin(), takes.end(),
                        [&] (const auto& take)
                        {
                            if (take.trackId.toString().toStdString() == trackId)
                                return true;
                            const auto* track = tracktion::findAudioTrackForID (project.edit(), take.trackId);
                            return track != nullptr && wanted != nullptr && track->isAChildOf (*wanted);
                        });
}

schema::RecordingState Recorder::state() const
{
    schema::RecordingState state;
    state.active = isTakePending();
    if (!state.active)
        return state;
    state.startBeat = startBeat();
    state.currentBeat = currentBeat();
    for (const auto& take : takes)
        state.trackIds.push_back (take.trackId.toString().toStdString());
    return state;
}

std::optional<schema::TransportRecordingProgressParams> Recorder::progress()
{
    // T-213: a stopped take does not grow any more; clients keep the last progress until state() says it is over.
    if (!isActive() || isPlayHeadBraked (project.edit().engine))
        return std::nullopt;
    drainMidiNotes();
    schema::TransportRecordingProgressParams params;
    const auto now = playheadTime (project.edit()); // one reading: a held note ends exactly at currentBeat
    params.startBeat = startBeat();
    params.currentBeat = beatsAt (project.edit(), now);
    for (const auto& take : takes)
    {
        const auto takeStart = beatsAt (project.edit(), take.start);
        schema::RecordingTake out;
        out.trackId = take.trackId.toString().toStdString();
        out.start = takeStart;
        out.end = std::max (takeStart, params.currentBeat);
        if (take.midi)
            out.notes = notesSoFar (take, now);
        params.takes.push_back (std::move (out));
    }
    return params;
}
} // namespace vibe::model
