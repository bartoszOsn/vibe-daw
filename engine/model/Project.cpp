#include "vibe/model/Project.h"

#include "vibe/EngineHost.h"
#include "vibe/FolderDeleter.h"
#include "vibe/Paths.h"
#include "vibe/model/Automation.h"
#include "vibe/model/ClipWarp.h"
#include "vibe/model/Clips.h"
#include "vibe/model/KeyChanges.h"
#include "vibe/model/Master.h"
#include "vibe/model/Metronome.h"
#include "vibe/model/ProjectFile.h"
#include "vibe/model/Sampler.h"
#include "vibe/model/Tracks.h"

namespace vibe::model
{
std::optional<schema::ABComparison> abComparisonOf (const VersionLinks& links)
{
    if (!links.ab)
        return std::nullopt;
    schema::ABComparison comparison;
    comparison.a = links.ab->a;
    comparison.b = links.ab->b;
    comparison.active = links.ab->active;
    return comparison;
}

std::unique_ptr<Project> Project::createEmpty (tracktion::Engine& engine, const ProjectSettings& settings)
{
    JUCE_ASSERT_MESSAGE_THREAD

    const auto id = tracktion::ProjectItemID::createNewID (0);

    tracktion::Edit::Options options{engine, tracktion::loadEditFromFile (engine, {}, id), id};
    options.role = tracktion::Edit::forEditing;
    options.numAudioTracks = 0; // an empty project has no tracks
    // Tracktion's default (-3 dB) would make every render 3 dB low (T-049).
    options.defaultMasterVolumedB = newProjectMasterVolumeDb;

    auto edit = tracktion::Edit::createEdit (std::move (options));

    auto& tempoSequence = edit->tempoSequence;
    // Set on the state: TempoSetting::setBpm() clamps to Tracktion's UI range (<= 300 BPM); the schema allows 999.
    tempoSequence.getTempo (0)->state.setProperty (tracktion::IDs::bpm, settings.tempoBpm, nullptr);
    auto* timeSig = tempoSequence.getTimeSig (0);
    timeSig->numerator = settings.timeSignatureNumerator;
    timeSig->denominator = settings.timeSignatureDenominator;

    // Tracktion creates some Edit-level state lazily (e.g. the scene list, when the first audio track
    // initialises). Created inside an undo transaction it breaks undoing that transaction (JUCE asserts
    // in AddOrRemoveChildAction::undo), so materialise it now, outside the undo history.
    edit->getSceneList();

    tempoSequence.updateTempoData();
    initialiseDefaultLoop (*edit);
    setMetronome (*edit, defaultMetronome()); // T-072: not Tracktion's engine-wide last click level

    auto project = std::make_unique<Project> (std::move (edit));
    project->settlePendingChanges();

    // Creating and initialising the project is not an undoable step.
    project->undoManager().clearUndoHistory();

    return project;
}

void Project::sortLikeTracktion()
{
    // TrackList::newObjectAdded() triggers an AsyncUpdater whose handleAsyncUpdate() runs exactly this with
    // the Edit's UndoManager. Running it now records the moves (if any) in the current command's
    // transaction; the deferred call then finds the children sorted and records nothing.
    tracktion::TrackList::sortTracksByType (trackEdit->state, &trackEdit->getUndoManager());

    // ClipOwner::ClipList re-sorts a track's clips (by start) from an AsyncUpdater after a clip is added,
    // moved or resized; do it now so the moves belong to this command.
    sortClipsLikeTracktion (*trackEdit, &trackEdit->getUndoManager());
}

void Project::settleBetweenBatchCommands()
{
    JUCE_ASSERT_MESSAGE_THREAD

    if (trackEdit->isLoading())
        return;
    sortLikeTracktion();
    loadPendingSamplerSounds (*trackEdit); // also spreads reading the files over the batch
    if (curveWatcher->takeChanged())
        refreshAutomation (*trackEdit);
}

void Project::settlePendingChanges()
{
    JUCE_ASSERT_MESSAGE_THREAD

    if (trackEdit->isLoading())
        return;

    sortLikeTracktion();

    // Tracktion re-evaluates which tracks mute and solo silence from an AsyncUpdater after tracks are added, removed
    // or grouped (T-122); do it now, so playback and renders follow the command at once. Records nothing.
    trackEdit->updateMuteSoloStatuses();

    // Edit's own pending timer work (playback-graph restart); not recorded in the UndoManager, but keeps
    // the Edit consistent before the next command reads it.
    trackEdit->dispatchPendingUpdatesSynchronously();

    // T-045: samplers load changed sounds (read their files) from the message loop; load them now. Records nothing.
    loadPendingSamplerSounds (*trackEdit);

    // T-077: Tracktion rebuilds automation streams from a timer after a curve changes (e.g. a tempo change remaps
    // points); build them now, so playback and renders follow the command at once. Records nothing.
    refreshAutomation (*trackEdit);
    (void)curveWatcher->takeChanged();

    // T-071: Tracktion's input assignments follow undo/redo and other track changes. Records nothing.
    if (inputSync != nullptr)
        inputSync->applyIfPending();

    // T-132: stretched audio for the current tempo and clips. Records nothing.
    if (warpSync != nullptr)
        warpSync->update();
}

Project::PluginOrderWatcher::PluginOrderWatcher (tracktion::Edit& editToWatch)
    : edit (editToWatch)
    , state (editToWatch.state)
{
    state.addListener (this);
}

Project::PluginOrderWatcher::~PluginOrderWatcher()
{
    state.removeListener (this);
}

void Project::PluginOrderWatcher::valueTreeChildOrderChanged (juce::ValueTree& parent, int oldIndex, int newIndex)
{
    if (parent.getChild (oldIndex).hasType (tracktion::IDs::PLUGIN) ||
        parent.getChild (newIndex).hasType (tracktion::IDs::PLUGIN))
        edit.restartPlayback();
}

Project::CurveWatcher::CurveWatcher (tracktion::Edit& editToWatch)
    : state (editToWatch.state)
{
    state.addListener (this);
}

Project::CurveWatcher::~CurveWatcher()
{
    state.removeListener (this);
}

void Project::CurveWatcher::note (juce::ValueTree tree)
{
    for (; !changed && tree.isValid(); tree = tree.getParent())
        changed = tree.hasType (tracktion::IDs::AUTOMATIONCURVE);
}

void Project::CurveWatcher::valueTreeChildAdded (juce::ValueTree& parent, juce::ValueTree& child)
{
    // A track or device can bring curves along.
    if (tracktion::TrackList::isTrack (child) || child.hasType (tracktion::IDs::PLUGIN) ||
        child.hasType (tracktion::IDs::AUTOMATIONCURVE))
        changed = true;
    note (parent);
}

void Project::CurveWatcher::valueTreeChildRemoved (juce::ValueTree& parent, juce::ValueTree& child, int)
{
    valueTreeChildAdded (parent, child);
}

Project::StagingFolder::StagingFolder (tracktion::Engine& engineToUse)
    : engine (engineToUse)
    , path (vibe::temporaryDirectory().getChildFile ("vibe-unsaved-" + juce::Uuid().toString()))
{
}

Project::StagingFolder::~StagingFolder()
{
    JUCE_ASSERT_MESSAGE_THREAD
    // Only ever our own private folder (a fresh UUID name), never a project folder.
    if (!path.isDirectory())
        return;
    if (auto* deleter = folderDeleter (engine))
        deleter->deleteFolder (path);
    else
        path.deleteRecursively();
}

Project::Project (std::unique_ptr<tracktion::Edit> edit)
    : stagingFolder (std::make_shared<StagingFolder> (edit->engine))
    , trackEdit (std::move (edit))
    , loopTimeSync (std::make_unique<LoopTimeSync> (*trackEdit))
    , playbackController (std::make_unique<PlaybackController> (*trackEdit))
    , pluginOrderWatcher (std::make_unique<PluginOrderWatcher> (*trackEdit))
    , curveWatcher (std::make_unique<CurveWatcher> (*trackEdit))
    , masterVolumeSync (std::make_unique<MasterVolumeSync> (*trackEdit))
    , sendLevelSync (std::make_unique<SendLevelSync> (*trackEdit))
    , heldNotes (std::make_unique<LiveNotes> (*trackEdit))
    , watchedTargets (std::make_unique<LiveWatches> (*trackEdit))
    , inputSync (std::make_unique<TrackInputSync> (*trackEdit, *playbackController, *heldNotes))
    , takeRecorder (std::make_unique<Recorder> (*this))
{
    if (auto* cache = stretchedAudioCache (trackEdit->engine))
        warpSync = std::make_unique<WarpSync> (*trackEdit, *cache);
    pointEditAt (stagingFolder->path);
    initialiseMetronome (*trackEdit); // T-072; records no undo action
}

void Project::setFolder (const juce::File& newFolder)
{
    const auto oldRoot = audioRoot();
    projectFolder = newFolder;
    pointEditAt (audioRoot());

    // Audio clips cache their resolved source file (tracktion::Clip::getCurrentSourceFile(), set when the clip is
    // initialised), and live playback nodes open it when the graph is built. Re-resolve the files and rebuild the
    // graph, so a running transport reads the copies in the new folder (first save, save-as) instead of the old or
    // staging folder (T-022).
    if (audioRoot() != oldRoot)
    {
        for (auto* track : arrangementTracks (*trackEdit))
            for (auto* clip : track->getClips())
                if (auto* audioClip = dynamic_cast<tracktion::WaveAudioClip*> (clip))
                    audioClip->sourceMediaChanged();
        reloadSamplerFiles (*trackEdit); // T-045: sampler sounds resolve their files the same way
        trackEdit->restartPlayback();
    }
}

juce::File Project::audioRoot() const
{
    return projectFolder != juce::File{} ? projectFolder : stagingFolder->path;
}

std::optional<juce::File> Project::existingAudioFolder() const
{
    const auto folder = audioRoot().getChildFile (projectFiles::audioFolderName);
    if (folder.isDirectory())
        return folder;
    if (projectFolder != juce::File{} && !projectFolder.isDirectory())
        return std::nullopt;
    if (folder.createDirectory().failed())
        return std::nullopt;
    return folder;
}

void Project::pointEditAt (const juce::File& root)
{
    // Tracktion's default filePathResolver resolves a relative clip source path as a sibling of this file.
    trackEdit->editFileRetriever = [editFile = root.getChildFile (projectFiles::editFileName)] { return editFile; };
}

Project::~Project()
{
    JUCE_ASSERT_MESSAGE_THREAD;
}

schema::Project Project::snapshot() const
{
    auto& editRef = const_cast<tracktion::Edit&> (*trackEdit); // Tracktion's accessors are not const

    schema::Project result;
    const auto& tempoSequence = editRef.tempoSequence;
    result.tempoBpm = tempoSequence.getTempo (0)->getBpm();

    const auto* timeSig = tempoSequence.getTimeSig (0);
    result.timeSignature.numerator = timeSig->numerator.get();
    result.timeSignature.denominator = timeSig->denominator.get();

    result.loop = loopOf (editRef);
    result.keyChanges = keyChangesOf (editRef);

    // Display order, groups included (Tracks.h).
    result.tracks = trackList (editRef);
    result.master = toSchemaMaster (editRef);

    result.dirty = savedState.isDirty();
    result.ab = abComparisonOf (versions);

    if (projectFolder != juce::File{})
    {
        result.path = projectFolder.getFullPathName().toStdString();
        result.name = projectFolder.getFileNameWithoutExtension().toStdString();
    }
    if (const auto folder = existingAudioFolder())
        result.audioFolder = folder->getFullPathName().toStdString();

    return result;
}
} // namespace vibe::model
