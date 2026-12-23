#include "ProjectFileCommands.h"

#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/ProjectFile.h"
#include "vibe/versioning/ProjectVersions.h"

namespace vibe::commands
{
namespace
{
namespace sc = vibe::schema::commands;

/** Maps a model failure to a command failure. invalid_params keeps the dispatcher's convention
    (data.path = JSON path of the parameter); the other codes carry the file system path in data.path. */
[[noreturn]] void fail (const model::ProjectFileFailure& failure)
{
    switch (failure.error)
    {
    case model::ProjectFileError::invalidPath:
        throw CommandFailure (ErrorCode::invalidParams, "params.path: " + failure.message,
                              nlohmann::json{{"path", "params.path"}});
    case model::ProjectFileError::notFound:
        throw CommandFailure (ErrorCode::notFound, failure.message, nlohmann::json{{"path", failure.path}});
    case model::ProjectFileError::invalidProject:
        throw CommandFailure (ErrorCode::invalidProject, failure.message, nlohmann::json{{"path", failure.path}});
    case model::ProjectFileError::ioError:
        break;
    }
    throw CommandFailure (ErrorCode::ioError, failure.message, nlohmann::json{{"path", failure.path}});
}

juce::File folderFromParam (const std::string& path)
{
    auto parsed = model::projectFolderFromPath (path);
    if (const auto* problem = std::get_if<model::ProjectFileFailure> (&parsed))
        fail (*problem);
    return std::get<juce::File> (parsed);
}
} // namespace

void registerProjectFileCommands (CommandDispatcher& dispatcher)
{
    dispatcher.registerHandler<sc::ProjectSave> (
        [] (CommandContext& context, const schema::ProjectSaveParams& params)
        {
            auto& project = context.requireProject();

            juce::File folder;
            if (params.path)
                folder = folderFromParam (*params.path);
            else if (project.folder() != juce::File{})
                folder = project.folder();
            else
                throw CommandFailure (
                    ErrorCode::noPath,
                    "The project has never been saved; pass params.path (an absolute path ending in .vibe)",
                    nlohmann::json{{"path", "params.path"}});

            const bool folderChanged = folder != project.folder();

            // T-079: head.json must never claim that a replaced project file holds a version (crash safety).
            if (const auto problem = versioning::projectFileSaving (project, folder))
                juce::Logger::writeToLog ("Vibe DAW: project.save: " + juce::String (problem->message) + " (" +
                                          juce::String (problem->path) + ")");

            if (const auto result = model::saveProject (project, folder);
                const auto* problem = std::get_if<model::ProjectFileFailure> (&result))
                fail (*problem);

            // saveProject leaves no undo actions. If it ever did, the dispatcher would revert them and report
            // internal_error; the project must then not count as saved (its state would not match the file).
            if (project.undoManager().getNumActionsInCurrentTransaction() > 0)
                throw CommandFailure (ErrorCode::internalError,
                                      "project.save changed undoable project state while saving",
                                      nlohmann::json{{"method", "project.save"}});

            // T-034: dirty is false until the next change (T-101: unless live gestures are open).
            project.savePoint().markSaved (context.gestures().size() > 0);

            // T-086: the file just written is the base of later recovery copies (dead sessions' entries stay).
            context.autosave().projectSaved (folder);

            // T-079: record which version the project file holds (versions/head.json). The project file is saved
            // already, so a failure here is no save failure; head.json stays invalidated (projectFileSaving), so
            // a reopened project counts as unversioned and the next switch keeps its state.
            if (const auto problem = versioning::projectFileSaved (project, folderChanged))
                juce::Logger::writeToLog ("Vibe DAW: project.save: " + juce::String (problem->message) + " (" +
                                          juce::String (problem->path) + ")");
            return schema::ProjectSaveResult{folder.getFullPathName().toStdString()};
        });

    dispatcher.registerHandler<sc::ProjectOpen> (
        [] (CommandContext& context, const schema::ProjectOpenParams& params)
        {
            const auto folder = folderFromParam (params.path);

            auto opened = model::openProject (context.engine(), folder);
            if (const auto* problem = std::get_if<model::ProjectFileFailure> (&opened))
                fail (*problem); // the open project (if any) is left untouched

            auto& openedProject = *std::get<std::unique_ptr<model::Project>> (opened);
            context.autosave().projectFileRead (folder);   // T-086: the base of later recovery copies
            versioning::projectFileOpened (openedProject); // T-079
            context.setProject (std::move (std::get<std::unique_ptr<model::Project>> (opened)));
            return schema::ProjectOpenResult{context.requireProject().snapshot()};
        },
        ProjectRequirement::none);
}
} // namespace vibe::commands
