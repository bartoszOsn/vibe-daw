#pragma once

#include "vibe/model/LiveNotes.h"
#include "vibe/model/LiveWatches.h"
#include "vibe/model/Master.h"
#include "vibe/model/Recording.h"
#include "vibe/model/SavePoint.h"
#include "vibe/model/Sends.h"
#include "vibe/model/TrackInputs.h"
#include "vibe/model/Transport.h"
#include "vibe/schema/Commands.h"

#include <tracktion_engine/tracktion_engine.h>

#include <memory>
#include <optional>
#include <string>
#include <utility>

namespace vibe::model
{
class WarpSync; // ClipWarp.h

/** T-080: the A/B comparison pair (version.setAB): a version id per slot and the slot the state belongs to. */
struct ABPair
{
    std::string a;
    std::string b;
    /** The slot the open project's state belongs to; nothing after a switch to a version in neither slot. */
    std::optional<schema::ABSlot> active;
};

/** T-079: how the open project relates to its saved versions (vibe/versioning/ProjectVersions.h). */
struct VersionLinks
{
    /** The version the project's state is based on: the one saved or switched to last (the parent of the next). */
    std::optional<std::string> current;
    /** The version whose state the project file (project.tracktionedit) holds, if known. */
    std::optional<std::string> projectFile;
    /** T-080: the A/B pair; versions of this project folder only, so it goes with the other links. */
    std::optional<ABPair> ab;
};

/** T-080: `ab` of project.get / transport.get: the pair and its active slot, nothing when no pair is set. */
[[nodiscard]] std::optional<schema::ABComparison> abComparisonOf (const VersionLinks& links);

/** Initial settings of a new project. */
struct ProjectSettings
{
    double tempoBpm = 120.0;
    int timeSignatureNumerator = 4;
    int timeSignatureDenominator = 4;
};

/**
    The open project: owns the tracktion::Edit and converts it to the schema `Project` snapshot.

    State changes go through the command layer (engine/commands); handlers use edit() to mutate the
    Edit. Changes made through the Edit's ValueTree/CachedValues are recorded by its UndoManager.

    Threading: create, use and destroy on the JUCE message thread. Must be destroyed before the
    tracktion::Engine it was created from.
*/
class Project final
{
public:
    /** Creates a new empty project (no tracks) with the given tempo and time signature.
        The undo history is empty. */
    static std::unique_ptr<Project> createEmpty (tracktion::Engine& engine, const ProjectSettings& settings = {});

    /** Takes ownership of an existing Edit. Prefer createEmpty(). */
    explicit Project (std::unique_ptr<tracktion::Edit> edit);
    ~Project();

    Project (const Project&) = delete;
    Project& operator= (const Project&) = delete;

    [[nodiscard]] tracktion::Edit& edit() noexcept { return *trackEdit; }
    [[nodiscard]] const tracktion::Edit& edit() const noexcept { return *trackEdit; }

    [[nodiscard]] juce::UndoManager& undoManager() noexcept { return trackEdit->getUndoManager(); }

    /** Play/stop of this project's transport (T-016). */
    [[nodiscard]] PlaybackController& playback() noexcept { return *playbackController; }

    /** T-071: keeps Tracktion's input assignments in step with the tracks' inputs, monitoring and arm. */
    [[nodiscard]] TrackInputSync& inputs() noexcept { return *inputSync; }

    /** T-073: recording into new clips (transport.record). */
    [[nodiscard]] Recorder& recorder() noexcept { return *takeRecorder; }

    /** T-132: the stretched audio of warped clips; nullptr if the engine was not made by an EngineHost. */
    [[nodiscard]] WarpSync* warpedAudio() noexcept { return warpSync.get(); }

    /** T-125: notes played live on a track's instrument (track.noteOn, track.noteOff, track.playNote). */
    [[nodiscard]] LiveNotes& liveNotes() noexcept { return *heldNotes; }

    /** T-127: the devices and tracks whose live data clients get (live.watch). */
    [[nodiscard]] LiveWatches& liveWatches() noexcept { return *watchedTargets; }
    [[nodiscard]] const LiveWatches& liveWatches() const noexcept { return *watchedTargets; }

    /** Performs, synchronously, the follow-up changes Tracktion would otherwise make later from the message
        loop and record in the UndoManager on their own (so they would become a separate, unnamed undo step,
        or end up in whatever transaction is open when they run). Currently: TrackList's deferred
        "sort tracks by type" (triggered whenever a track is added) and ClipOwner::ClipList's deferred "sort clips
        by start" (triggered when a clip is added, moved or resized). Idempotent; changes nothing if the Edit
        is already settled. Called by the command dispatcher at the end of every undoable command, inside
        that command's transaction (ADR-015: one command = one undo step). */
    void settlePendingChanges();

    /** T-207: the part of settlePendingChanges() that the next command of an edit.batch depends on: the order of tracks
        and clips, loaded sampler sounds and, if a curve changed, automated parameter values. The rest only serves
        playback (above all the playback graph, built anew from the whole project) and is done once, when the batch
       ends: done after every command, it made a batch cost its length times the size of the project. */
    void settleBetweenBatchCommands();

    /** Unsaved-changes tracking (`dirty` in the snapshot, T-034). A new or opened project is clean. */
    [[nodiscard]] SavePoint& savePoint() noexcept { return savedState; }

    /** T-079: links to the project's saved versions; whether the state is stored in a version is tracked by
        savePoint() (hasUnversionedChanges). Empty for a new project. */
    [[nodiscard]] VersionLinks& versionLinks() noexcept { return versions; }

    /** Snapshot as returned by `project.get`. Deterministic for a given Edit state. */
    [[nodiscard]] schema::Project snapshot() const;

    /** The project folder (`<name>.vibe`) this project was last saved to or opened from; an invalid
        File (juce::File{}) if it has never been saved. See ProjectFile.h. */
    [[nodiscard]] const juce::File& folder() const noexcept { return projectFolder; }

    /** Makes `newFolder` the project's folder. Also points the Edit's file retriever at the folder's Edit file, so
        relative audio source paths (`audio/<hash>.wav`, AudioFiles.h) resolve inside `newFolder`. */
    void setFolder (const juce::File& newFolder);

    /** The folder that relative audio source paths of this project resolve against: folder() once the project
        has been saved or opened, otherwise a private staging folder in the system temp directory (created on
        first use by the audio store, deleted with this Project). Its `audio/` subfolder holds the imported
        audio files (T-021, ADR in DECISIONS.md). */
    [[nodiscard]] juce::File audioRoot() const;

    /** T-210: the `audio/` folder of audioRoot() for clients, created if it is missing (the staging folder before the
        first import, or an `audio/` that a copy or a checkout of the project dropped because it was empty). nullopt
        if it cannot be created, or if the project folder itself is gone: a query never brings that back. */
    [[nodiscard]] std::optional<juce::File> existingAudioFolder() const;

    /** The start of the names of staging folders. */
    static constexpr const char* stagingFolderPrefix = "vibe-unsaved-";

    /** T-086: this project's private staging folder (audioRoot() while it has no folder; may not exist yet). */
    [[nodiscard]] const juce::File& stagingRoot() const noexcept { return stagingFolder->path; }

    /** T-213: the staging folder with its audio files outlives this project while the result exists. Release it on the
        message thread, before the engine goes (T-215: the last holder gives the folder to folderDeleter()). */
    [[nodiscard]] std::shared_ptr<const void> keepAudioFiles() const noexcept { return stagingFolder; }

private:
    /** Deletes the staging folder (if it was created) when its last holder is destroyed: the Project, after the Edit,
        or a render that still reads the files (keepAudioFiles()). In the background if the engine has a
        folderDeleter() (T-215). Destroyed on the message thread, before the engine. */
    struct StagingFolder final
    {
        explicit StagingFolder (tracktion::Engine& engineToUse);
        ~StagingFolder();
        StagingFolder (const StagingFolder&) = delete;
        StagingFolder& operator= (const StagingFolder&) = delete;

        tracktion::Engine& engine;
        juce::File path;
    };

    void pointEditAt (const juce::File& root);

    /** Rebuilds the playback graph when plugins change order in a plugin list (device.move, its undo/redo):
        Tracktion restarts playback when plugins are added or removed, not when they are reordered (T-040). */
    class PluginOrderWatcher final : private juce::ValueTree::Listener
    {
    public:
        explicit PluginOrderWatcher (tracktion::Edit& edit);
        ~PluginOrderWatcher() override;
        PluginOrderWatcher (const PluginOrderWatcher&) = delete;
        PluginOrderWatcher& operator= (const PluginOrderWatcher&) = delete;

    private:
        void valueTreeChildOrderChanged (juce::ValueTree& parent, int oldIndex, int newIndex) override;

        tracktion::Edit& edit;
        juce::ValueTree state;
    };

    /** T-207: notes whether an automation curve may have changed, so that a batch refreshes the curves (all of them)
       only after commands that touched one. */
    class CurveWatcher final : private juce::ValueTree::Listener
    {
    public:
        explicit CurveWatcher (tracktion::Edit& edit);
        ~CurveWatcher() override;
        CurveWatcher (const CurveWatcher&) = delete;
        CurveWatcher& operator= (const CurveWatcher&) = delete;

        /** True if a curve may have changed since the last call. */
        [[nodiscard]] bool takeChanged() noexcept { return std::exchange (changed, false); }

    private:
        void note (juce::ValueTree tree);
        void valueTreePropertyChanged (juce::ValueTree& tree, const juce::Identifier&) override { note (tree); }
        void valueTreeChildAdded (juce::ValueTree& parent, juce::ValueTree& child) override;
        void valueTreeChildRemoved (juce::ValueTree& parent, juce::ValueTree& child, int) override;
        void valueTreeChildOrderChanged (juce::ValueTree& parent, int, int) override { note (parent); }

        juce::ValueTree state;
        bool changed = true;
    };

    /** The changes that commands (or the end of a command) need: order of tracks and clips. Recorded for undo. */
    void sortLikeTracktion();

    std::shared_ptr<const StagingFolder> stagingFolder; // declared first: destroyed after the Edit released its files
    std::unique_ptr<tracktion::Edit> trackEdit;
    juce::File projectFolder;
    SavePoint savedState;
    VersionLinks versions;
    std::unique_ptr<LoopTimeSync> loopTimeSync;             // destroyed before the Edit
    std::unique_ptr<PlaybackController> playbackController; // destroyed before the Edit
    std::unique_ptr<PluginOrderWatcher> pluginOrderWatcher; // destroyed before the Edit
    std::unique_ptr<CurveWatcher> curveWatcher;             // T-207; destroyed before the Edit
    std::unique_ptr<MasterVolumeSync> masterVolumeSync;     // destroyed before the Edit
    std::unique_ptr<SendLevelSync> sendLevelSync;           // destroyed before the Edit
    std::unique_ptr<LiveNotes> heldNotes;                   // destroyed before the Edit
    std::unique_ptr<LiveWatches> watchedTargets;            // destroyed before the Edit
    std::unique_ptr<TrackInputSync> inputSync;              // destroyed before the Edit (uses playback and live notes)
    std::unique_ptr<WarpSync> warpSync;                     // T-132; destroyed before the Edit; may be null
    std::unique_ptr<Recorder> takeRecorder;                 // destroyed first (uses playback and inputs)
};
} // namespace vibe::model
