#include "VersionCommands.h"

#include "TransportCommands.h"

#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/CompressedAudio.h"
#include "vibe/model/Metronome.h"
#include "vibe/model/Transport.h"
#include "vibe/versioning/ProjectVersions.h"
#include "vibe/versioning/VersionDiff.h"

#include <algorithm>
#include <chrono>
#include <optional>

namespace vibe::commands
{
namespace
{
namespace sc = vibe::schema::commands;

[[noreturn]] void fail (const versioning::VersionFailure& failure)
{
    switch (failure.error)
    {
    case versioning::VersionError::noPath:
        throw CommandFailure (ErrorCode::noPath, failure.message);
    case versioning::VersionError::invalidName:
        throw CommandFailure (ErrorCode::invalidParams, failure.message, nlohmann::json{{"path", failure.path}});
    case versioning::VersionError::versionNotFound:
        throw CommandFailure (ErrorCode::versionNotFound, failure.message, nlohmann::json{{"versionId", failure.path}});
    case versioning::VersionError::invalidVersion:
        throw CommandFailure (ErrorCode::invalidProject, failure.message, nlohmann::json{{"path", failure.path}});
    case versioning::VersionError::ioError:
        break;
    }
    throw CommandFailure (ErrorCode::ioError, failure.message, nlohmann::json{{"path", failure.path}});
}

schema::ProjectVersion toSchema (const versioning::VersionInfo& info)
{
    schema::ProjectVersion version;
    version.id = info.id;
    version.name = info.name;
    version.note = info.note;
    version.timestamp = info.timestamp;
    version.parent = info.parent;
    version.auto_ = info.automatic;
    return version;
}

model::Project& requireSavedProject (CommandContext& context)
{
    auto& project = context.requireProject();
    if (project.folder() == juce::File{})
        throw CommandFailure (ErrorCode::noPath,
                              "The project has never been saved, so it has no versions; save it with project.save "
                              "(with a path) first");
    return project;
}

versioning::VersionInfo save (CommandContext& context, model::Project& project, const std::string& name,
                              const std::optional<std::string>& note, bool automatic)
{
    auto saved = versioning::saveVersion (project, name, note, automatic, context.gestures().size() > 0);
    if (const auto* problem = std::get_if<versioning::VersionFailure> (&saved))
        fail (*problem);

    // Writing the snapshot must not record undo actions (flushedEditXml reverts its flush). If it ever did, the
    // dispatcher would revert them and report internal_error.
    if (project.undoManager().getNumActionsInCurrentTransaction() > 0)
        throw CommandFailure (ErrorCode::internalError, "Saving a version changed undoable project state");
    return std::get<versioning::VersionInfo> (saved);
}

/** Name of the automatic version that keeps the changes made since the last version. */
std::string autoVersionName (const std::string& targetId)
{
    return "Before switching to " + targetId;
}

using Clock = std::chrono::steady_clock;

/** Where the open project's play head was when a switch was requested (T-104), if it was running then. */
struct PlayheadAnchor
{
    std::optional<tracktion::TimePosition> runningFrom; ///< the play head position, if it was moving
    Clock::time_point at = Clock::now();
};

/** Reads the play head now. It only moves while playing with an audio device open (without one it gets no blocks),
    and not yet while play is pending (the audio thread has not started it). */
PlayheadAnchor anchorPlayhead (CommandContext& context, model::Project& project)
{
    PlayheadAnchor anchor;
    auto& edit = project.edit();
    const auto* playbackContext = edit.getTransport().getCurrentPlaybackContext();
    if (project.playback().isPlayRequested() && model::isActuallyPlaying (edit) && playbackContext != nullptr &&
        playbackContext->isPlaying() &&
        context.engine().getDeviceManager().deviceManager.getCurrentAudioDevice() != nullptr)
        anchor.runningFrom = model::playheadTime (edit);
    anchor.at = Clock::now();
    return anchor;
}

tracktion::TimeDuration elapsedSince (Clock::time_point start)
{
    return tracktion::TimeDuration::fromSeconds (std::chrono::duration<double> (Clock::now() - start).count());
}

/**
    Makes `next` the open project keeping the transport (T-080): if the old project plays, the new one plays on, and
    the metronome settings stay as they were (T-072: like the play state they are not part of the comparison).

    T-104: playback resumes where uninterrupted playback would be, not where the old play head is when it stops:
    the position at the request (`anchor`) plus the wall time elapsed since, wrapped by the loop. Loading the other
    version can stall the audio device (seen on Windows: the old play head stood still for the whole load), so the
    old play head alone would make the new version start late by the load time. The time the replacement itself
    takes (destroying the old Edit, allocating the new one's playback context) is added the same way.

    The position is carried in beats: when both versions have the same tempo the time position is the same; when the
    tempos differ, the same bar and beat plays on (positionSeconds changes).
*/
void replaceKeepingTransport (CommandContext& context, std::unique_ptr<model::Project> next,
                              const PlayheadAnchor& anchor)
{
    auto& old = context.requireProject();
    const bool playing = old.playback().isPlayRequested();
    auto& oldEdit = old.edit();
    const auto position = playing && anchor.runningFrom
                              ? model::continuedPlayheadTime (oldEdit, *anchor.runningFrom, elapsedSince (anchor.at))
                              : model::playheadTime (oldEdit);
    const auto beats = oldEdit.tempoSequence.toBeats (position).inBeats();
    const auto metronome = model::metronomeOf (oldEdit);
    const auto startBeats = old.playback().startBeats(); // T-189: playback goes on, so transport.stop returns there
    const auto stoppedAt = Clock::now();
    if (playing)
        old.playback().stop();
    context.noteVersionSwitchPhase (CommandContext::VersionSwitchPhase::oldStopped);

    context.setProject (std::move (next));
    context.noteVersionSwitchPhase (CommandContext::VersionSwitchPhase::replaced);

    auto& project = context.requireProject();
    auto& edit = project.edit();
    model::setMetronome (edit, metronome);
    if (!playing || !anchor.runningFrom)
    {
        model::setPlayheadBeats (edit, beats);
        if (playing)
        {
            model::allocatePlaybackContext (edit);
            model::waitForCompressedAudio (edit, edit.getTransport().getPosition());
            project.playback().playFrom (edit.getTransport().getPosition(), startBeats);
        }
        return;
    }

    // Allocate the playback context first (the slow part of starting playback) and let compressed audio get ready
    // (T-193), then add all the time since the old project stopped.
    const auto carriedOver = edit.tempoSequence.toTime (tracktion::BeatPosition::fromBeats (std::max (0.0, beats)));
    model::allocatePlaybackContext (edit);
    model::waitForCompressedAudio (edit, model::continuedPlayheadTime (edit, carriedOver, elapsedSince (stoppedAt)));
    context.noteVersionSwitchPhase (CommandContext::VersionSwitchPhase::contextAllocated);
    const auto resumeAt = model::continuedPlayheadTime (edit, carriedOver, elapsedSince (stoppedAt));
    // playFrom: a resume point in the last 0.1 s of the loop must not jump to the loop start.
    project.playback().playFrom (resumeAt, startBeats);
    context.noteVersionSwitchPhase (CommandContext::VersionSwitchPhase::playStarted);
}

/**
    Switches the open project to version `id` (version.switch, T-079): loads it first (if it cannot be loaded,
    nothing changes), keeps changes that are not in any version as an automatic version, then replaces the project
    keeping the transport. The A/B pair (T-080) is `newPair` if given, else the current one (after the automatic
    version, which moves the slot being left to it); its active slot is the one holding `id`, if any.
    Returns the automatic version, if one was saved.
*/
std::optional<schema::ProjectVersion> switchTo (CommandContext& context, model::Project& project, const std::string& id,
                                                std::optional<model::ABPair> newPair = {})
{
    // The old version keeps playing while the new one loads; replaceKeepingTransport resumes the new one where
    // playback would be had it never stopped (T-104).
    const auto anchor = anchorPlayhead (context, project);
    context.noteVersionSwitchPhase (CommandContext::VersionSwitchPhase::requested);
    auto loaded = versioning::loadVersion (context.engine(), project, id);
    if (const auto* problem = std::get_if<versioning::VersionFailure> (&loaded))
        fail (*problem);
    auto switched = std::move (std::get<std::unique_ptr<model::Project>> (loaded));
    if (context.versionLoadedHookForTests)
        context.versionLoadedHookForTests();
    context.noteVersionSwitchPhase (CommandContext::VersionSwitchPhase::loaded);

    std::optional<schema::ProjectVersion> autoVersion;
    if (project.savePoint().hasUnversionedChanges() || context.gestures().size() > 0)
    {
        // No work is lost: keep the changes not stored in any version as an automatic version.
        autoVersion = toSchema (save (context, project, autoVersionName (id), std::nullopt, true));
        // The automatic version may now be what the project file holds (it was clean); then the switched
        // state is not.
        switched->versionLinks().projectFile = project.versionLinks().projectFile;
        if (switched->versionLinks().projectFile != id)
            switched->savePoint().markUnsaved();
    }
    context.noteVersionSwitchPhase (CommandContext::VersionSwitchPhase::changesKept);

    auto ab = newPair ? std::move (newPair) : project.versionLinks().ab;
    if (ab)
        ab->active = id == ab->a   ? std::optional (schema::ABSlot::a)
                     : id == ab->b ? std::optional (schema::ABSlot::b)
                                   : std::nullopt;
    switched->versionLinks().ab = std::move (ab);

    replaceKeepingTransport (context, std::move (switched), anchor);
    return autoVersion;
}

/** Fails with version_not_found unless `id` is a version of `project` (checked before anything changes). */
void requireVersion (model::Project& project, const std::string& id)
{
    if (!versioning::versionExists (project.folder(), id))
        throw CommandFailure (ErrorCode::versionNotFound, "No version with id \"" + id + "\"",
                              nlohmann::json{{"versionId", id}});
}

/** version.diff's name for the open project's current state. */
constexpr const char* currentState = "current";

/** The state `id` names for version.diff: the open project's (currentState) or a version loaded read-only. */
versioning::DiffState diffState (CommandContext& context, model::Project& project, const std::string& id)
{
    if (id == currentState)
        return versioning::diffStateOf (project);
    auto loaded = versioning::loadVersionForReading (context.engine(), project.folder(), id);
    if (const auto* problem = std::get_if<versioning::VersionFailure> (&loaded))
        fail (*problem);
    return versioning::diffStateOf (*std::get<std::unique_ptr<model::Project>> (loaded));
}

/** The result of version.setAB / version.toggleAB: the open project, its transport and its A/B pair. */
template <typename Result>
Result abResult (CommandContext& context, std::optional<schema::ProjectVersion> autoVersion)
{
    auto& project = context.requireProject();
    Result result;
    result.project = project.snapshot();
    result.transport = currentTransportState (project);
    result.ab = model::abComparisonOf (project.versionLinks()).value();
    result.autoVersion = std::move (autoVersion);
    return result;
}
} // namespace

void registerVersionCommands (CommandDispatcher& dispatcher)
{
    dispatcher.registerHandler<sc::VersionSave> (
        [] (CommandContext& context, const schema::VersionSaveParams& params)
        {
            auto& project = requireSavedProject (context);
            return schema::VersionSaveResult{toSchema (save (context, project, params.name, params.note, false))};
        });

    dispatcher.registerHandler<sc::VersionList> (
        [] (CommandContext& context, const schema::VersionListParams&)
        {
            auto& project = requireSavedProject (context);
            schema::VersionListResult result;
            for (const auto& info : versioning::listVersions (project.folder()))
                result.versions.push_back (toSchema (info));
            result.current = project.versionLinks().current;
            return result;
        });

    dispatcher.registerHandler<sc::VersionDiff> (
        [] (CommandContext& context, const schema::VersionDiffParams& params)
        {
            auto& project = requireSavedProject (context);
            // Unknown ids fail before anything is loaded.
            for (const auto* id : {&params.from, &params.to})
                if (*id != currentState)
                    requireVersion (project, *id);

            const auto from = diffState (context, project, params.from);
            const auto to = params.to == params.from ? from : diffState (context, project, params.to);
            const auto maxChanges = static_cast<std::size_t> (
                params.maxChanges.value_or (static_cast<std::int64_t> (versioning::defaultMaxChanges)));
            auto diff = versioning::diffStates (from, to, maxChanges);

            schema::VersionDiffResult result;
            result.from = params.from;
            result.to = params.to;
            result.summary = std::move (diff.summary);
            result.changeCount = diff.changeCount;
            result.changes = std::move (diff.changes);
            result.truncated = diff.truncated;
            return result;
        });

    dispatcher.registerHandler<sc::VersionSwitch> (
        [] (CommandContext& context, const schema::VersionSwitchParams& params)
        {
            auto& project = requireSavedProject (context);
            schema::VersionSwitchResult result;
            result.autoVersion = switchTo (context, project, params.id);
            result.project = context.requireProject().snapshot();
            return result;
        });

    dispatcher.registerHandler<sc::VersionSetAB> (
        [] (CommandContext& context, const schema::VersionSetABParams& params)
        {
            auto& project = requireSavedProject (context);
            if (params.a == params.b)
                throw CommandFailure (ErrorCode::invalidParams, "params.b: must be a different version than params.a",
                                      nlohmann::json{{"path", "params.b"}});
            requireVersion (project, params.a);
            requireVersion (project, params.b);

            model::ABPair pair{params.a, params.b, std::nullopt};
            const auto& current = project.versionLinks().current;
            const bool stateIsAVersion =
                current && !project.savePoint().hasUnversionedChanges() && context.gestures().size() == 0;
            if (current && (*current == pair.a || *current == pair.b))
            {
                // The state is (based on) one of the slots: nothing to load, that slot is active.
                pair.active = *current == pair.a ? schema::ABSlot::a : schema::ABSlot::b;
                std::optional<schema::ProjectVersion> autoVersion;
                if (!stateIsAVersion)
                {
                    // Edits since that version: kept as an automatic version that takes the slot, as toggleAB does
                    // with the slot being left. Saved before the pair is set, so a failure changes nothing.
                    auto& slot = *pair.active == schema::ABSlot::a ? pair.a : pair.b;
                    autoVersion = toSchema (
                        save (context, project,
                              std::string ("Edits kept in A/B slot ") + (*pair.active == schema::ABSlot::a ? "A" : "B"),
                              std::nullopt, true));
                    slot = autoVersion->id;
                }
                project.versionLinks().ab = std::move (pair);
                return abResult<schema::VersionSetABResult> (context, std::move (autoVersion));
            }
            const auto a = pair.a;
            return abResult<schema::VersionSetABResult> (context, switchTo (context, project, a, std::move (pair)));
        });

    dispatcher.registerHandler<sc::VersionToggleAB> (
        [] (CommandContext& context, const schema::VersionToggleABParams&)
        {
            auto& project = requireSavedProject (context);
            const auto& ab = project.versionLinks().ab;
            if (!ab)
                throw CommandFailure (ErrorCode::abNotSet,
                                      "No A/B pair is set; pick two versions with version.setAB first");
            const auto target = ab->active == schema::ABSlot::a ? ab->b : ab->a;
            return abResult<schema::VersionToggleABResult> (context, switchTo (context, project, target));
        });
}
} // namespace vibe::commands
