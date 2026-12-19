#include "vibe/commands/CommandDispatcher.h"

#include "AudioClipCommands.h"
#include "ClipCommands.h"
#include "ClipEditCommands.h"
#include "CoreCommands.h"
#include "DeviceCommands.h"
#include "ProjectFileCommands.h"
#include "RenderCommands.h"
#include "TrackCommands.h"
#include "TransportCommands.h"

namespace vibe::commands
{
namespace
{
/** Splits a SchemaError message ("<RootType>.a.b[2]: what") into a params path and the reason.
    The root type name (e.g. ProjectNewParams) is replaced by "params". */
CommandError invalidParamsFromSchemaError (const std::string& what)
{
    std::string where;
    std::string reason = what;

    if (const auto colon = what.find (": "); colon != std::string::npos)
    {
        where = what.substr (0, colon);
        reason = what.substr (colon + 2);
    }

    std::string path = "params";
    if (const auto rest = where.find_first_of (".["); rest != std::string::npos)
        path += where.substr (rest);

    return CommandError{ErrorCode::invalidParams, path + ": " + reason, nlohmann::json{{"path", path}}};
}

/** T-024: refusal of a mutating command for a caller with AccessLevel::read. */
CommandResult permissionDenied (std::string_view method)
{
    return CommandResult::failure (ErrorCode::permissionDenied,
                                   "Permission denied: " + std::string (method) +
                                       " changes the project or engine state and this connection has read-only "
                                       "access",
                                   nlohmann::json{{"method", std::string (method)}});
}
} // namespace

std::string_view toString (ErrorCode code) noexcept
{
    switch (code)
    {
    case ErrorCode::unknownCommand:
        return "unknown_command";
    case ErrorCode::invalidParams:
        return "invalid_params";
    case ErrorCode::noProject:
        return "no_project";
    case ErrorCode::notImplemented:
        return "not_implemented";
    case ErrorCode::internalError:
        return "internal_error";
    case ErrorCode::noPath:
        return "no_path";
    case ErrorCode::notFound:
        return "not_found";
    case ErrorCode::invalidProject:
        return "invalid_project";
    case ErrorCode::ioError:
        return "io_error";
    case ErrorCode::trackNotFound:
        return "track_not_found";
    case ErrorCode::limitExceeded:
        return "limit_exceeded";
    case ErrorCode::clipNotFound:
        return "clip_not_found";
    case ErrorCode::noteNotFound:
        return "note_not_found";
    case ErrorCode::clipOverlap:
        return "clip_overlap";
    case ErrorCode::permissionDenied: // T-024
        return "permission_denied";
    }
    return "internal_error";
}

nlohmann::json CommandResult::toJson() const
{
    if (ok())
        return nlohmann::json{{"ok", true}, {"result", value()}};

    const auto& err = error();
    nlohmann::json errorJson{{"code", std::string (toString (err.code))}, {"message", err.message}};
    if (!err.data.is_null())
        errorJson["data"] = err.data;

    return nlohmann::json{{"ok", false}, {"error", std::move (errorJson)}};
}

model::Project& CommandContext::requireProject()
{
    if (openProject == nullptr)
        throw CommandFailure (ErrorCode::noProject, "No project is open; call project.new first");

    return *openProject;
}

void CommandContext::setProject (std::unique_ptr<model::Project> newProject)
{
    // Destroy the old Edit before the new one takes its place.
    openProject.reset();
    openProject = std::move (newProject);
}

CommandDispatcher::CommandDispatcher (tracktion::Engine& engine)
    : commandContext (engine)
{
    JUCE_ASSERT_MESSAGE_THREAD;
    registerCoreCommands (*this);
    registerProjectFileCommands (*this);
    registerTrackCommands (*this);
    registerClipCommands (*this);
    registerClipEditCommands (*this);
    registerDeviceCommands (*this);
    registerTransportCommands (*this);
    registerRenderCommands (*this); // T-089

    registerAudioClipCommands (*this); // T-021
}

CommandDispatcher::~CommandDispatcher()
{
    JUCE_ASSERT_MESSAGE_THREAD;
}

bool CommandDispatcher::addHandler (CommandSpec spec, Handler handler)
{
    if (spec.undoable)
    {
        spec.project = ProjectRequirement::required; // undo history lives in the project's Edit
        spec.mutates = true;                         // an undo step is a change
    }

    auto name = spec.name;
    const auto [it, inserted] = handlers.try_emplace (std::move (name), Entry{std::move (spec), std::move (handler)});
    return inserted;
}

bool CommandDispatcher::registerCustomCommand (CommandSpec spec, Handler handler)
{
    if (schema::findCommand (spec.name) != nullptr)
        return false; // schema commands must use registerHandler<Cmd>()

    return addHandler (std::move (spec), std::move (handler));
}

bool CommandDispatcher::hasHandler (std::string_view method) const
{
    return handlers.find (method) != handlers.end();
}

bool CommandDispatcher::isMutating (std::string_view method) const
{
    const auto it = handlers.find (method);
    return it != handlers.end() && it->second.spec.mutates;
}

std::vector<std::string> CommandDispatcher::registeredCommands() const
{
    std::vector<std::string> names;
    names.reserve (handlers.size());
    for (const auto& [name, entry] : handlers)
        names.push_back (name);
    return names;
}

CommandResult CommandDispatcher::dispatch (std::string_view method, const nlohmann::json& params,
                                           AccessLevel access) noexcept
{
    JUCE_ASSERT_MESSAGE_THREAD;

    try
    {
        const auto it = handlers.find (method);
        if (it == handlers.end())
        {
            if (const auto* info = schema::findCommand (method); info != nullptr)
            {
                if (access == AccessLevel::read && info->mutates)
                    return permissionDenied (method);
                return CommandResult::failure (ErrorCode::notImplemented,
                                               "Command is not implemented yet: " + std::string (method));
            }

            return CommandResult::failure (ErrorCode::unknownCommand, "Unknown command: " + std::string (method),
                                           nlohmann::json{{"method", std::string (method)}});
        }

        // T-024: checked before params and project, so a read-only caller learns nothing but the refusal.
        if (access == AccessLevel::read && it->second.spec.mutates)
            return permissionDenied (method);

        if (!params.is_null() && !params.is_object())
            return CommandResult::failure (ErrorCode::invalidParams, "params: expected an object",
                                           nlohmann::json{{"path", "params"}});

        return run (it->second, params.is_null() ? nlohmann::json::object() : params);
    }
    catch (...)
    {
        // Only reachable if building the error itself fails (e.g. out of memory).
        return CommandResult::failure (CommandError{ErrorCode::internalError, "Internal error", nullptr});
    }
}

CommandDispatcher::UndoFingerprint CommandDispatcher::undoFingerprint()
{
    auto* const project = commandContext.project();
    if (project == nullptr)
        return {};

    const auto& undoManager = project->undoManager();
    return UndoFingerprint{project, undoManager.getUndoDescriptions().size(), undoManager.getRedoDescriptions().size(),
                           undoManager.getNumActionsInCurrentTransaction()};
}

bool CommandDispatcher::UndoFingerprint::unchangedSince (const UndoFingerprint& earlier) const noexcept
{
    // Tracktion's UndoTransactionTimer calls beginNewTransaction() ~350 ms after a change, which makes
    // getNumActionsInCurrentTransaction() read 0 without any new undo action. An action recorded after that
    // starts a new undo step (undoSteps grows) and one recorded after edit.undo drops the redo history
    // (redoSteps shrinks), so the step counts are the reliable signal; the action count only adds the case
    // of an action merged into the open transaction before the timer fired.
    return project == earlier.project && undoSteps == earlier.undoSteps && redoSteps == earlier.redoSteps &&
           (actionsInCurrentTransaction == earlier.actionsInCurrentTransaction || actionsInCurrentTransaction == 0);
}

CommandResult CommandDispatcher::run (const Entry& entry, const nlohmann::json& params)
{
    // Undo actions recorded between two commands come from asynchronous Edit changes (AsyncUpdater, timer)
    // that settlePendingChanges() does not cover yet: they become an unnamed undo step of their own (or,
    // after edit.undo, drop the redo history). Add the missing case to Project::settlePendingChanges().
    jassert (fingerprintAfterLastCommand.project != commandContext.project() ||
             undoFingerprint().unchangedSince (fingerprintAfterLastCommand));

    auto result = runInTransaction (entry, params);
    fingerprintAfterLastCommand = undoFingerprint();
    return result;
}

CommandResult CommandDispatcher::runInTransaction (const Entry& entry, const nlohmann::json& params)
{
    const auto& spec = entry.spec;

    if (spec.project == ProjectRequirement::required && commandContext.project() == nullptr)
        return CommandResult::failure (ErrorCode::noProject, "No project is open; call project.new first");

    // Every command that runs with an open project starts a fresh undo transaction, so nothing it does can
    // be merged into the previous command's undo step. Undoable commands name it after themselves.
    model::Project* const project = commandContext.project();
    juce::UndoManager* const undoManager = project != nullptr ? &project->undoManager() : nullptr;
    if (undoManager != nullptr)
        undoManager->beginNewTransaction (spec.undoable ? juce::String (spec.name) : juce::String());

    // Reverts whatever the command recorded in its transaction (only valid while the project is unchanged).
    const auto rollBack = [undoManager]
    {
        if (undoManager != nullptr)
            undoManager->undoCurrentTransactionOnly();
    };

    auto result = runHandler (entry, params, spec.undoable ? rollBack : std::function<void()>{});

    // Perform Tracktion's deferred follow-up changes now, inside this command's transaction.
    // If that fails, revert the whole command like a failing handler.
    if (spec.undoable && result.ok() && commandContext.project() == project && project != nullptr)
    {
        try
        {
            project->settlePendingChanges();
        }
        catch (const std::exception& error)
        {
            rollBack();
            return CommandResult::failure (ErrorCode::internalError,
                                           std::string (spec.name) + " failed while settling changes: " + error.what(),
                                           nlohmann::json{{"method", spec.name}});
        }
        catch (...)
        {
            rollBack();
            return CommandResult::failure (ErrorCode::internalError,
                                           std::string (spec.name) + " failed while settling changes",
                                           nlohmann::json{{"method", spec.name}});
        }
    }

    // A non-undoable command must not leave undo actions behind: they would form an undo step that
    // edit.undo could revert although the command claims not to be undoable. Treat it as a handler bug:
    // revert the changes and report internal_error. Commands that replace the project (project.new)
    // start from a cleared history and are not checked against the old project's UndoManager.
    if (!spec.undoable && undoManager != nullptr && commandContext.project() == project &&
        undoManager->getNumActionsInCurrentTransaction() > 0)
    {
        rollBack();
        return CommandResult::failure (ErrorCode::internalError,
                                       std::string (spec.name) +
                                           " is not undoable but changed undoable project state; changes reverted",
                                       nlohmann::json{{"method", spec.name}});
    }

    return result;
}

CommandResult CommandDispatcher::runHandler (const Entry& entry, const nlohmann::json& params,
                                             const std::function<void()>& rollBackOnFailure)
{
    const auto& spec = entry.spec;
    const auto rollBack = [&rollBackOnFailure]
    {
        if (rollBackOnFailure)
            rollBackOnFailure();
    };

    try
    {
        return CommandResult::success (entry.handler (commandContext, params));
    }
    catch (const CommandFailure& failure)
    {
        rollBack();
        return CommandResult::failure (failure.code, failure.what(), failure.data);
    }
    catch (const schema::SchemaError& error)
    {
        rollBack();
        return CommandResult::failure (invalidParamsFromSchemaError (error.what()));
    }
    catch (const nlohmann::json::exception& error)
    {
        rollBack();
        return CommandResult::failure (ErrorCode::invalidParams, std::string ("params: ") + error.what());
    }
    catch (const std::exception& error)
    {
        rollBack();
        return CommandResult::failure (ErrorCode::internalError, std::string (spec.name) + " failed: " + error.what());
    }
    catch (...)
    {
        rollBack();
        return CommandResult::failure (ErrorCode::internalError, std::string (spec.name) + " failed");
    }
}
} // namespace vibe::commands
