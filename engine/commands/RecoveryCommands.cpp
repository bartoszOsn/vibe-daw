#include "RecoveryCommands.h"

#include "vibe/commands/CommandDispatcher.h"

namespace vibe::commands
{
namespace
{
namespace sc = vibe::schema::commands;

schema::EngineSettings engineSettings (const recovery::AutosaveSettings& settings)
{
    schema::EngineSettings result;
    result.autosave.enabled = settings.enabled;
    result.autosave.intervalSeconds = settings.intervalSeconds;
    result.autosave.afterCommands = settings.afterCommands;
    return result;
}

schema::RecoveryEntry toSchema (const recovery::RecoveryEntry& entry)
{
    schema::RecoveryEntry result;
    result.id = entry.id;
    result.savedAt = entry.savedAt;
    result.name = entry.name;
    if (entry.projectFolder)
        result.projectPath = entry.projectFolder->getFullPathName().toStdString();
    result.projectFileNewer = entry.projectFileNewer;
    result.trackCount = entry.trackCount;
    return result;
}

recovery::RecoveryEntry requireEntry (CommandContext& context, const std::string& id)
{
    auto entry = context.autosave().find (id);
    if (!entry)
        throw CommandFailure (ErrorCode::notFound, "No recoverable work with id \"" + id + "\" (see recovery.list)",
                              nlohmann::json{{"id", id}});
    return std::move (*entry);
}
} // namespace

void registerRecoveryCommands (CommandDispatcher& dispatcher)
{
    dispatcher.registerHandler<sc::SettingsGet> ([] (CommandContext& context, const schema::SettingsGetParams&)
                                                 { return engineSettings (context.autosave().settings()); },
                                                 ProjectRequirement::none);

    dispatcher.registerHandler<sc::SettingsSet> (
        [] (CommandContext& context, const schema::SettingsSetParams& params)
        {
            auto& autosave = context.autosave();
            auto settings = autosave.settings();
            if (params.autosave)
            {
                // The schema bounds the integers (1..3600, 0..10000).
                if (params.autosave->enabled)
                    settings.enabled = *params.autosave->enabled;
                if (params.autosave->intervalSeconds)
                    settings.intervalSeconds = static_cast<int> (*params.autosave->intervalSeconds);
                if (params.autosave->afterCommands)
                    settings.afterCommands = static_cast<int> (*params.autosave->afterCommands);
            }
            if (const auto problem = autosave.applySettings (settings))
                throw CommandFailure (ErrorCode::ioError, *problem, nullptr);
            return engineSettings (autosave.settings());
        },
        ProjectRequirement::none);

    dispatcher.registerHandler<sc::RecoveryList> (
        [] (CommandContext& context, const schema::RecoveryListParams&)
        {
            schema::RecoveryListResult result;
            for (const auto& entry : context.autosave().list())
                result.entries.push_back (toSchema (entry));
            return result;
        },
        ProjectRequirement::none);

    dispatcher.registerHandler<sc::RecoveryRestore> (
        [] (CommandContext& context, const schema::RecoveryRestoreParams& params)
        {
            const auto entry = requireEntry (context, params.id);
            // Like New/Open in the UI: unsaved work of the open project is never thrown away without being asked.
            if (auto* current = context.project();
                current != nullptr && current->savePoint().isDirty() && !params.discardCurrent.value_or (false))
                throw CommandFailure (
                    ErrorCode::invalidParams,
                    "The open project has unsaved changes; save it first (project.save) or pass discardCurrent: true "
                    "to replace it and lose them",
                    nlohmann::json{{"path", "params.discardCurrent"}, {"id", params.id}});

            auto loaded = context.autosave().load (context.engine(), entry);
            if (const auto* problem = std::get_if<model::ProjectFileFailure> (&loaded))
                throw CommandFailure (problem->error == model::ProjectFileError::ioError ? ErrorCode::ioError
                                                                                         : ErrorCode::invalidProject,
                                      problem->message, nlohmann::json{{"path", problem->path}, {"id", params.id}});

            context.setProject (std::move (std::get<std::unique_ptr<model::Project>> (loaded)));
            // The entry now belongs to the restored project: its files stay until that is saved (or replaced).
            if (!context.autosave().adopt (entry, context.projectGeneration()))
                juce::Logger::writeToLog ("Vibe DAW: recovery.restore: another engine took recovery entry " +
                                          juce::String (entry.id));
            return schema::RecoveryRestoreResult{context.requireProject().snapshot()};
        },
        ProjectRequirement::none);

    dispatcher.registerHandler<sc::RecoveryDiscard> (
        [] (CommandContext& context, const schema::RecoveryDiscardParams& params)
        {
            const auto entry = requireEntry (context, params.id);
            if (!context.autosave().discard (entry))
                throw CommandFailure (
                    ErrorCode::ioError, "Cannot delete all files of recovery entry " + entry.id,
                    nlohmann::json{{"path", entry.entryFolder.getFullPathName().toStdString()}, {"id", entry.id}});
            return schema::RecoveryDiscardResult{entry.id};
        },
        ProjectRequirement::none);
}
} // namespace vibe::commands
