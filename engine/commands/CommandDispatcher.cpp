#include "vibe/commands/CommandDispatcher.h"

#include "AnalysisCommands.h"
#include "AppCommands.h"
#include "AudioClipCommands.h"
#include "AudioDeviceCommands.h"
#include "AutomationCommands.h"
#include "ClipCommands.h"
#include "ClipEditCommands.h"
#include "CoreCommands.h"
#include "DeviceCommands.h"
#include "MixerCommands.h"
#include "PluginCommands.h"
#include "PluginEditorCommands.h"
#include "ProjectFileCommands.h"
#include "RecoveryCommands.h"
#include "RenderCommands.h"
#include "SamplerCommands.h"
#include "SendCommands.h"
#include "TrackCommands.h"
#include "TransportCommands.h"
#include "VersionCommands.h"
#include "vibe/model/Recording.h"

#include <chrono>
#include <cstdint>
#include <utility>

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

/** Most commands one edit.batch may contain (T-028). */
constexpr std::size_t maxBatchCommands = 256;

/** T-024: refusal of a mutating command for a caller with AccessLevel::read. */
CommandResult permissionDenied (std::string_view method)
{
    return CommandResult::failure (ErrorCode::permissionDenied,
                                   "Permission denied: " + std::string (method) +
                                       " changes the project or engine state and this connection has read-only "
                                       "access",
                                   nlohmann::json{{"method", std::string (method)}});
}

/** T-073: tells the open project's recorder that a command runs (model::Recorder::commandStarted). The project may be
    replaced by the command (project.open, ...); then the old one is gone and the new one never saw the start. */
class RecorderCommandScope
{
public:
    explicit RecorderCommandScope (CommandContext& owner)
        : context (owner)
        , project (owner.project())
        , generation (owner.projectGeneration())
    {
        if (project != nullptr)
            project->recorder().commandStarted();
    }

    ~RecorderCommandScope()
    {
        if (project != nullptr && context.project() == project && context.projectGeneration() == generation)
            project->recorder().commandEnded();
    }

    RecorderCommandScope (const RecorderCommandScope&) = delete;
    RecorderCommandScope& operator= (const RecorderCommandScope&) = delete;

private:
    CommandContext& context;
    model::Project* const project;
    const std::uint64_t generation;
};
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
    case ErrorCode::deviceNotFound: // T-040
        return "device_not_found";
    case ErrorCode::notSupported: // T-044
        return "not_supported";
    case ErrorCode::versionNotFound: // T-079
        return "version_not_found";
    case ErrorCode::abNotSet: // T-080
        return "ab_not_set";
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
    // Gestures hold values of the old Edit (T-101); forget them before it goes. Their later calls are ignored (T-080).
    openGestures.closeForReplacement (std::chrono::steady_clock::now());
    // Destroy the old Edit before the new one takes its place.
    openProject.reset();
    openProject = std::move (newProject);
    ++generation;                   // T-086
    parameterGestureStarts.clear(); // device ids belong to the old project
}

void CommandContext::noteParameterGestureStart (const std::string& deviceId, const std::string& parameterId,
                                                float normalized)
{
    parameterGestureStarts.try_emplace ({deviceId, parameterId}, normalized);
}

std::optional<float> CommandContext::takeParameterGestureStart (const std::string& deviceId,
                                                                const std::string& parameterId)
{
    const auto it = parameterGestureStarts.find ({deviceId, parameterId});
    if (it == parameterGestureStarts.end())
        return std::nullopt;
    const auto start = it->second;
    parameterGestureStarts.erase (it);
    return start;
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

    registerAudioClipCommands (*this);    // T-021
    registerMixerCommands (*this);        // T-047
    registerPluginCommands (*this);       // T-039
    registerSendCommands (*this);         // T-048
    registerSamplerCommands (*this);      // T-045
    registerPluginEditorCommands (*this); // T-044
    registerAppCommands (*this);          // T-099
    registerAnalysisCommands (*this);     // T-063
    registerAutomationCommands (*this);   // T-077
    registerVersionCommands (*this);      // T-079
    registerRecoveryCommands (*this);     // T-086
    registerAudioDeviceCommands (*this);  // T-070

    // T-028: edit.batch runs other handlers, so the dispatcher itself implements it.
    [[maybe_unused]] const bool added = addHandler (
        CommandSpec{std::string (schema::commands::EditBatch::name), schema::commands::EditBatch::undoable,
                    ProjectRequirement::required, schema::commands::EditBatch::mutates},
        [this] (CommandContext& context, const nlohmann::json& params) { return runBatch (context, params); });
    jassert (added);
}

CommandDispatcher::~CommandDispatcher()
{
    JUCE_ASSERT_MESSAGE_THREAD;
    autosaveTimer.reset();
    // T-086: a clean shutdown leaves the last state recoverable (the project is destroyed with commandContext).
    if (!commandRunning)
    {
        // T-073: a take in progress first becomes its own undo step, so the final copy holds it (ADR-094).
        collectEngineChanges();
        if (finishRecording())
            commandContext.autosave().noteCommand (commandContext.project(), commandContext.projectGeneration(),
                                                   std::chrono::steady_clock::now());
        commandContext.autosave().shutdown (commandContext.project(), commandContext.projectGeneration());
    }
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
    collectEngineChanges(); // T-073: a step the recorder added on its own between commands
    // Undo actions recorded between two commands come from asynchronous Edit changes (AsyncUpdater, timer)
    // that settlePendingChanges() does not cover yet: they become an unnamed undo step of their own (or,
    // after edit.undo, drop the redo history). Add the missing case to Project::settlePendingChanges().
    jassert (fingerprintAfterLastCommand.project != commandContext.project() ||
             undoFingerprint().unchangedSince (fingerprintAfterLastCommand));

    struct RunningFlag
    {
        bool& flag;
        const bool previous = std::exchange (flag, true);
        ~RunningFlag() { flag = previous; }
    };
    auto result = [&]
    {
        const RunningFlag running{commandRunning};
        finishRecordingBefore (entry.spec, params);
        const RecorderCommandScope recorderScope{commandContext};
        return runInTransaction (entry, params);
    }();
    fingerprintAfterLastCommand = undoFingerprint();

    // T-086: autosave counts changes (and drops its recovery copy at once when the project is saved).
    if (result.ok() && entry.spec.mutates)
        commandContext.autosave().noteCommand (commandContext.project(), commandContext.projectGeneration(),
                                               std::chrono::steady_clock::now());
    return result;
}

namespace
{
class AutosaveTimer final : public juce::Timer
{
public:
    explicit AutosaveTimer (CommandDispatcher& owner)
        : dispatcher (owner)
    {
    }

    void timerCallback() override { dispatcher.runAutosave(); }

private:
    CommandDispatcher& dispatcher;
};
} // namespace

void CommandDispatcher::enableAutosave (const juce::File& stateFolder, const juce::File& recoveryParent)
{
    JUCE_ASSERT_MESSAGE_THREAD;
    commandContext.autosave().enable (stateFolder, recoveryParent);
    if (autosaveTimer == nullptr)
        autosaveTimer = std::make_unique<AutosaveTimer> (*this);
    autosaveTimer->startTimer (1000);
}

recovery::AutosaveOutcome CommandDispatcher::runAutosave (std::chrono::steady_clock::time_point now)
{
    JUCE_ASSERT_MESSAGE_THREAD;
    if (commandRunning)
        return recovery::AutosaveOutcome::idle;
    const auto outcome = commandContext.autosave().tick (commandContext.project(), commandContext.projectGeneration(),
                                                         commandContext.gestures().size() > 0, now);
    // The snapshot (flushedEditXml) reverts its own transaction; keep the between-commands check exact anyway.
    if (outcome == recovery::AutosaveOutcome::written)
        fingerprintAfterLastCommand = undoFingerprint();
    return outcome;
}

std::vector<std::string> CommandDispatcher::closeGesturesOf (GestureOwner owner)
{
    return closeGestures (
        commandContext.gestures().takeIf ([owner] (const OpenGesture& gesture) { return gesture.owner == owner; }));
}

std::vector<std::string> CommandDispatcher::closeIdleGestures (std::chrono::steady_clock::time_point now,
                                                               std::chrono::milliseconds idle)
{
    return closeGestures (commandContext.gestures().takeIf ([now, idle] (const OpenGesture& gesture)
                                                            { return now - gesture.lastCall >= idle; }));
}

std::vector<std::string> CommandDispatcher::closeGestures (std::vector<OpenGesture> gestures)
{
    JUCE_ASSERT_MESSAGE_THREAD;

    std::vector<std::string> recorded;
    auto* const project = commandContext.project();
    if (project == nullptr || gestures.empty())
        return recorded;

    auto& undoManager = project->undoManager();
    for (auto& gesture : gestures)
    {
        if (!gesture.recordUndoStep)
            continue;
        undoManager.beginNewTransaction (juce::String (gesture.method));
        try
        {
            gesture.recordUndoStep();
            project->settlePendingChanges();
        }
        catch (...)
        {
            undoManager.undoCurrentTransactionOnly();
            continue;
        }
        if (undoManager.getNumActionsInCurrentTransaction() > 0)
        {
            project->savePoint().stepAdded();
            recorded.push_back (gesture.method);
        }
    }
    // Like a command: the next command must not take these steps for asynchronous changes.
    fingerprintAfterLastCommand = undoFingerprint();
    return recorded;
}

void CommandDispatcher::finishRecordingBefore (const CommandSpec& spec, const nlohmann::json& params)
{
    // T-073: the take becomes one undo step of its own, before the command's transaction (like a closed gesture).
    auto* const project = commandContext.project();
    if (project == nullptr || !project->recorder().isActive() ||
        !commandEndsRecording (spec.name, params, project->recorder()))
        return;
    finishRecording();
}

bool CommandDispatcher::finishRecording()
{
    auto* const project = commandContext.project();
    if (project == nullptr || !project->recorder().isActive())
        return false;

    auto& undoManager = project->undoManager();
    undoManager.beginNewTransaction (juce::String (std::string (schema::commands::TransportRecord::name)));
    try
    {
        project->recorder().finishTake();
        project->settlePendingChanges();
    }
    catch (const std::exception& error)
    {
        juce::Logger::writeToLog (juce::String ("Vibe DAW: finishing the recording failed: ") + error.what());
        undoManager.undoCurrentTransactionOnly();
        return false;
    }
    if (undoManager.getNumActionsInCurrentTransaction() == 0)
        return false;
    project->savePoint().stepAdded();
    return true;
}

void CommandDispatcher::collectEngineChanges()
{
    auto* const project = commandContext.project();
    if (project == nullptr || !project->recorder().takeUnannouncedChange())
        return;
    engineChanges.emplace_back (schema::commands::TransportRecord::name);
    fingerprintAfterLastCommand = undoFingerprint();
    commandContext.autosave().noteCommand (project, commandContext.projectGeneration(),
                                           std::chrono::steady_clock::now());
}

std::vector<std::string> CommandDispatcher::takeEngineChanges()
{
    JUCE_ASSERT_MESSAGE_THREAD;
    if (!commandRunning)
        collectEngineChanges();
    return std::exchange (engineChanges, {});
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
    // The save point is not told: the undo history is as before. JUCE may bring back redo steps that an
    // earlier command dropped (its stash, see model::SavePoint); edit.redo and edit.getHistory ignore them.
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

    // T-034: a successful undoable command that recorded anything is a new undo step (a no-op records nothing
    // and adds no step); the project's save point uses it for `dirty`.
    if (spec.undoable && result.ok() && commandContext.project() == project && project != nullptr &&
        undoManager->getNumActionsInCurrentTransaction() > 0)
        project->savePoint().stepAdded();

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

nlohmann::json CommandDispatcher::runBatch (CommandContext& context, const nlohmann::json& params)
{
    // Runs inside edit.batch's own undo transaction (runInTransaction). Sub-commands call their handlers
    // directly, without starting transactions, so everything they record is one undo step; any failure is
    // rethrown, and runHandler() then rolls back the whole transaction.
    const auto batch = params.get<schema::EditBatchParams>();

    if (batch.commands.size() > maxBatchCommands)
        throw CommandFailure (ErrorCode::limitExceeded,
                              "params.commands: at most " + std::to_string (maxBatchCommands) +
                                  " commands per batch, got " + std::to_string (batch.commands.size()),
                              nlohmann::json{{"path", "params.commands"}, {"limit", maxBatchCommands}});

    // Check every entry before running anything.
    std::vector<const Entry*> entries;
    entries.reserve (batch.commands.size());
    for (std::size_t index = 0; index < batch.commands.size(); ++index)
    {
        const auto& method = batch.commands[index].method;
        const auto path = "params.commands[" + std::to_string (index) + "].method";
        const auto it = handlers.find (method);
        if (it == handlers.end())
            throw CommandFailure (ErrorCode::unknownCommand, path + ": unknown command " + method,
                                  nlohmann::json{{"index", index}, {"method", method}, {"path", path}});

        const auto& spec = it->second.spec;
        if (!spec.undoable || spec.name == schema::commands::EditBatch::name)
            throw CommandFailure (ErrorCode::invalidParams,
                                  path + ": " + method +
                                      " cannot be batched (only undoable commands other than edit.batch can)",
                                  nlohmann::json{{"index", index}, {"method", method}, {"path", path}});
        entries.push_back (&it->second);
    }

    auto& project = context.requireProject();
    project.undoManager().setCurrentTransactionName (
        juce::String (batch.label.value_or (std::string (schema::commands::EditBatch::name))));

    schema::EditBatchResult result;
    result.results.reserve (entries.size());
    for (std::size_t index = 0; index < entries.size(); ++index)
    {
        const auto& entry = *entries[index];
        const auto& subParams = batch.commands[index].params;
        // T-101: a live gesture is a sequence of calls, each applied at once; it cannot be part of one batch.
        if (subParams && subParams->is_object() && subParams->contains ("gesture") &&
            !subParams->at ("gesture").is_null())
        {
            const auto path = "params.commands[" + std::to_string (index) + "].params.gesture";
            throw CommandFailure (ErrorCode::invalidParams,
                                  path + ": gestures cannot be batched (send each call of a gesture on its own)",
                                  nlohmann::json{{"index", index}, {"method", entry.spec.name}, {"path", path}});
        }
        auto subResult = runHandler (entry, subParams.value_or (nlohmann::json::object()), {});

        if (!subResult.ok())
        {
            const auto& error = subResult.error();
            nlohmann::json data = nlohmann::json::object();
            if (error.data.is_object())
                data = error.data;
            else if (!error.data.is_null())
                data["details"] = error.data;
            // A path inside the entry's params is reported relative to the batch params.
            const auto prefix = "params.commands[" + std::to_string (index) + "].";
            if (const auto path = data.find ("path"); path != data.end() && path->is_string())
                *path = prefix + path->get<std::string>();
            data["index"] = index;
            data["method"] = entry.spec.name;
            throw CommandFailure (
                error.code, "commands[" + std::to_string (index) + "] (" + entry.spec.name + "): " + error.message,
                std::move (data));
        }

        // Later commands must see the settled state, as they would between separate commands.
        project.settlePendingChanges();
        result.results.push_back (subResult.value());
    }

    return nlohmann::json (result);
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
