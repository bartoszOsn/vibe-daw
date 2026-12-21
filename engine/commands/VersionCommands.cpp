#include "VersionCommands.h"

#include "vibe/commands/CommandDispatcher.h"
#include "vibe/versioning/ProjectVersions.h"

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

    dispatcher.registerHandler<sc::VersionSwitch> (
        [] (CommandContext& context, const schema::VersionSwitchParams& params)
        {
            auto& project = requireSavedProject (context);

            // Load the target first: if it cannot be loaded, nothing changes (no automatic version either).
            auto loaded = versioning::loadVersion (context.engine(), project, params.id);
            if (const auto* problem = std::get_if<versioning::VersionFailure> (&loaded))
                fail (*problem);
            auto switched = std::move (std::get<std::unique_ptr<model::Project>> (loaded));

            schema::VersionSwitchResult result;
            if (project.savePoint().hasUnversionedChanges() || context.gestures().size() > 0)
            {
                // No work is lost: keep the changes not stored in any version as an automatic version.
                const auto kept = save (context, project, autoVersionName (params.id), std::nullopt, true);
                result.autoVersion = toSchema (kept);
                // The automatic version may now be what the project file holds (it was clean); then the switched
                // state is not.
                switched->versionLinks().projectFile = project.versionLinks().projectFile;
                if (switched->versionLinks().projectFile != params.id)
                    switched->savePoint().markUnsaved();
            }

            context.setProject (std::move (switched));
            result.project = context.requireProject().snapshot();
            return result;
        });
}
} // namespace vibe::commands
