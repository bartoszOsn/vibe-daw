#include "vibe/model/Recording.h"

#include "vibe/model/AudioFiles.h"
#include "vibe/model/Clips.h"
#include "vibe/model/Metronome.h"
#include "vibe/model/Project.h"
#include "vibe/model/ProjectFile.h"
#include "vibe/model/TrackInputs.h"
#include "vibe/model/Tracks.h"
#include "vibe/model/Transport.h"

#include <algorithm>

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
} // namespace

Recorder::Recorder (Project& owner)
    : project (owner)
{
    project.edit().getTransport().addListener (this);
}

Recorder::~Recorder()
{
    cancelPendingUpdate();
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
    startTime = playheadTime (edit);
    takes.clear();
    for (auto* track : arrangementTracks (edit))
        if (isTrackArmed (*track) && findInputDevice (*track) != nullptr)
            takes.emplace_back (track->itemID, startTime);
    active = true;
    startPending = true;
    triggerAsyncUpdate(); // record() behind Tracktion's pending input updates (see the header)
    return std::nullopt;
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
    {
        const ScopedCountIn countIn (edit); // ADR-100: Tracktion's count-in mode only around record()
        project.playback().record();
    }

    auto* context = transport.getCurrentPlaybackContext();
    if (!transport.isRecording() || context == nullptr)
    {
        juce::Logger::writeToLog ("Vibe DAW: the engine could not start recording");
        active = false;
        takes.clear();
        project.playback().stop();
        unannouncedChange = true; // clients learn that recording.active is false (transport.record schema)
        return;
    }

    // The take start: the punch-in time of Tracktion's recording contexts.
    if (!takes.empty())
        startTime = takes.front().second;
    for (auto& take : takes)
        take.second = startTime;
}

void Recorder::prepareInputs()
{
    auto& edit = project.edit();
    const auto audioFolder = project.audioRoot().getChildFile (projectFiles::audioFolderName);
    if (const auto created = audioFolder.createDirectory(); created.failed())
        juce::Logger::writeToLog ("Vibe DAW: cannot create the audio folder " + audioFolder.getFullPathName());
    for (auto* track : arrangementTracks (edit))
        if (isTrackArmed (*track))
            if (auto* wave = dynamic_cast<tracktion::WaveInputDevice*> (findInputDevice (*track)))
                prepareWaveInput (*wave, audioFolder);
}

void Recorder::recordingAboutToStart (tracktion::InputDeviceInstance& instance, tracktion::EditItemID targetID)
{
    // At record() and for tracks punched in later (armed during the take). Kept in project.get track order.
    const auto punchIn = instance.getPunchInTime (targetID);
    for (const auto& take : takes)
        if (take.first == targetID)
            return;
    takes.emplace_back (targetID, punchIn);
    std::vector<std::pair<tracktion::EditItemID, tracktion::TimePosition>> ordered;
    for (auto* track : arrangementTracks (project.edit()))
        for (const auto& take : takes)
            if (take.first == track->itemID)
                ordered.push_back (take);
    takes = std::move (ordered);
}

void Recorder::recordingAboutToStop (tracktion::InputDeviceInstance&, tracktion::EditItemID)
{
    // Before Tracktion inserts the clips of a take it ends on its own (the transport stopped: not a single input
    // punched out while the take goes on): they go into a transport.record step of their own (see the header).
    if (finishing || !active || ownTransaction || runningCommands > 0 || project.edit().getTransport().isRecording())
        return;
    project.undoManager().beginNewTransaction (juce::String (std::string (schema::commands::TransportRecord::name)));
    ownTransaction = true;
}

void Recorder::finishTake()
{
    JUCE_ASSERT_MESSAGE_THREAD
    if (!active)
        return;
    if (startPending)
    {
        // Stopped before Tracktion started: nothing was recorded.
        cancelPendingUpdate();
        startPending = false;
        active = false;
        project.playback().stop();
        return;
    }

    {
        const juce::ScopedValueSetter<bool> stopping (finishing, true);
        // Tracktion stops the recording synchronously: recordingFinished() per track, then recordingStopped().
        project.playback().stop();
    }
    active = false;
    adoptRecordedClips();
    project.inputs().apply(); // input changes Tracktion refused while recording
}

void Recorder::recordingFinished (tracktion::InputDeviceInstance&, tracktion::EditItemID targetID,
                                  const juce::ReferenceCountedArray<tracktion::Clip>& clips)
{
    for (auto* clip : clips)
        if (clip != nullptr)
            recorded.push_back ({targetID, clip});
}

void Recorder::recordingStopped (tracktion::SyncPoint, bool)
{
    if (finishing)
        return; // finishTake() continues
    // Tracktion calls this twice when it stops on its own (clearPlayingFlags() -> performStopRecording(), then
    // performStop()); the second call, and any call without a take of ours, changes nothing.
    if (!active)
        return;
    // Tracktion ended the recording on its own (see the class comment).
    active = false;
    adoptRecordedClips();
    const bool ownStep = std::exchange (ownTransaction, false);
    if (runningCommands > 0)
        return; // the running command's undo step and project.changed cover it
    project.inputs().apply();
    project.settlePendingChanges();
    if (ownStep && project.undoManager().getNumActionsInCurrentTransaction() > 0)
        project.savePoint().stepAdded();
    unannouncedChange = true;
}

void Recorder::adoptRecordedClips()
{
    auto clips = std::move (recorded);
    recorded.clear();
    for (auto& entry : clips)
        if (auto* wave = dynamic_cast<tracktion::WaveAudioClip*> (entry.clip.get());
            wave != nullptr && wave->getParent())
            adoptAudioClip (*wave);
}

void Recorder::adoptAudioClip (tracktion::WaveAudioClip& clip)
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

    auto stored = storeRecordedAudioFile (project, file);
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

bool Recorder::isRecordingTrack (const std::string& trackId) const
{
    if (!isActive())
        return false;
    return std::any_of (takes.begin(), takes.end(),
                        [&] (const auto& take) { return take.first.toString().toStdString() == trackId; });
}

schema::RecordingState Recorder::state() const
{
    schema::RecordingState state;
    state.active = isActive();
    if (!state.active)
        return state;
    state.startBeat = startBeat();
    state.currentBeat = currentBeat();
    for (const auto& take : takes)
        state.trackIds.push_back (take.first.toString().toStdString());
    return state;
}

std::optional<schema::TransportRecordingProgressParams> Recorder::progress() const
{
    if (!isActive())
        return std::nullopt;
    schema::TransportRecordingProgressParams params;
    params.startBeat = startBeat();
    params.currentBeat = currentBeat();
    for (const auto& [id, start] : takes)
    {
        const auto takeStart = beatsAt (project.edit(), start);
        params.takes.push_back ({id.toString().toStdString(), takeStart, std::max (takeStart, params.currentBeat)});
    }
    return params;
}
} // namespace vibe::model
