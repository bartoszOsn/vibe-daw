#include "vibe/commands/CommandDispatcher.h"

#include "AnalysisCommands.h"
#include "AppCommands.h"
#include "AudioClipCommands.h"
#include "AudioDeviceCommands.h"
#include "AutomationCommands.h"
#include "BatchReferences.h"
#include "ClipCommands.h"
#include "ClipEditCommands.h"
#include "CoreCommands.h"
#include "DeviceCommands.h"
#include "DrumSynthCommands.h"
#include "GestureSupport.h"
#include "LiveNoteCommands.h"
#include "LiveWatchCommands.h"
#include "MixerCommands.h"
#include "PluginCommands.h"
#include "PluginEditorCommands.h"
#include "ProjectFileCommands.h"
#include "RecoveryCommands.h"
#include "RenderCommands.h"
#include "SampleCommands.h"
#include "SamplerCommands.h"
#include "SendCommands.h"
#include "TrackCommands.h"
#include "TransportCommands.h"
#include "VersionCommands.h"
#include "vibe/model/ClipWarp.h"
#include "vibe/model/ProjectFile.h"
#include "vibe/model/Recording.h"
#include "vibe/model/TempoDetections.h"
#include "vibe/model/Tracks.h"
#include "vibe/model/Transport.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <future>
#include <iterator>
#include <optional>
#include <string>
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
    case ErrorCode::stillStretching: // T-132
        return "still_stretching";
    case ErrorCode::projectChanged: // T-132
        return "project_changed";
    case ErrorCode::stillDetecting: // T-133
        return "still_detecting";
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
    openPreviews.closeForReplacement (std::chrono::steady_clock::now()); // T-156
    if (openProject != nullptr)                                          // T-127
    {
        auto ended = openProject->liveWatches().endAll();
        endedLiveWatches.insert (endedLiveWatches.end(), std::make_move_iterator (ended.begin()),
                                 std::make_move_iterator (ended.end()));
    }
    // Destroy the old Edit before the new one takes its place.
    openProject.reset();
    openProject = std::move (newProject);
    ++generation;                   // T-086
    parameterGestureStarts.clear(); // device ids belong to the old project
    if (openProject != nullptr && takesChangedHandler)
        openProject->recorder().setTakesChangedCallback (takesChangedHandler); // T-108
    if (openProject != nullptr)
        openProject->recorder().setTakeEndingCallback (
            [this] { return std::make_shared<PreviewRegistry::Pause> (openPreviews); });
}

std::vector<model::LiveWatches::Ended> CommandContext::takeEndedLiveWatches()
{
    auto ended = std::exchange (endedLiveWatches, {});
    if (openProject != nullptr)
        for (auto& watch : openProject->liveWatches().removeGone())
            ended.push_back (std::move (watch));
    return ended;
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

bool CommandContext::letOthersRun (bool now)
{
    JUCE_ASSERT_MESSAGE_THREAD;
    if (interlude == nullptr || (!now && std::chrono::steady_clock::now() - lastInterlude < interludeInterval))
        return true;

    const bool goOn = [this]
    {
        // Tracktion's timer would start another undo step in the middle of the command.
        std::optional<tracktion::Edit::UndoTransactionInhibitor> oneUndoStep;
        if (openProject != nullptr)
            oneUndoStep.emplace (openProject->edit());
        const auto run = interlude; // RpcServer::stop() may take it away while it runs
        return run();
    }();
    lastInterlude = std::chrono::steady_clock::now();
    return goOn;
}

void CommandContext::runInBackground (const std::function<void()>& work)
{
    JUCE_ASSERT_MESSAGE_THREAD;
    if (interlude == nullptr)
        return work();
    if (beforeInterludes)
        beforeInterludes();

    auto result = std::async (std::launch::async, work);
    while (result.wait_for (std::chrono::milliseconds (5)) != std::future_status::ready)
        (void)letOthersRun(); // when shutting down: files cannot be left half-written
    result.get();
}

CommandDispatcher::CommandDispatcher (tracktion::Engine& engine)
    : commandContext (engine)
{
    JUCE_ASSERT_MESSAGE_THREAD;
    commandContext.setBeforeInterludes ([this] { keepCommittedState(); });  // T-207
    commandContext.setTakesChangedHandler ([this] { noteTakesChanged(); }); // T-108
    registerCoreCommands (*this);
    registerProjectFileCommands (*this);
    registerTrackCommands (*this);
    registerClipCommands (*this);
    registerClipEditCommands (*this);
    registerDeviceCommands (*this);
    registerTransportCommands (*this);
    registerLiveNoteCommands (*this);
    registerLiveWatchCommands (*this); // T-127
    registerRenderCommands (*this);    // T-089

    registerAudioClipCommands (*this);    // T-021
    registerMixerCommands (*this);        // T-047
    registerPluginCommands (*this);       // T-039
    registerSendCommands (*this);         // T-048
    registerSamplerCommands (*this);      // T-045
    registerDrumSynthCommands (*this);    // T-144
    registerPluginEditorCommands (*this); // T-044
    registerAppCommands (*this);          // T-099
    registerAnalysisCommands (*this);     // T-063
    registerMaskingCommand (*this);       // T-150
    registerAutomationCommands (*this);   // T-077
    registerVersionCommands (*this);      // T-079
    registerRecoveryCommands (*this);     // T-086
    registerAudioDeviceCommands (*this);  // T-070
    registerSampleCommands (*this);       // T-148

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
        [[maybe_unused]] const auto withdrawn =
            commandContext.previews().removeIf ([] (const Preview&) { return true; }); // T-156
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

bool CommandDispatcher::addBackgroundHandler (
    CommandSpec spec, std::function<LongPart (CommandContext&, const nlohmann::json& params)> prepare)
{
    const auto name = spec.name;
    const bool added =
        addHandler (std::move (spec),
                    [this, prepare] (CommandContext& context, const nlohmann::json& params)
                    {
                        auto work = prepare (context, params);
                        if (prepared != nullptr)
                        {
                            prepared->longPart = std::move (work);
                            return nlohmann::json();
                        }
                        nlohmann::json result;
                        runWithMessageLoop ([&] (const TaskControl& control) { result = work (control); });
                        return result;
                    });
    if (added)
        handlers.find (name)->second.longRun = LongRun::job;
    return added;
}

bool CommandDispatcher::addFileReadHandler (
    CommandSpec spec, std::function<ReadPart (CommandContext&, const nlohmann::json& params)> prepare)
{
    const auto name = spec.name;
    const bool added = addHandler (std::move (spec),
                                   [this, prepare] (CommandContext& context, const nlohmann::json& params)
                                   {
                                       auto work = prepare (context, params);
                                       if (prepared != nullptr)
                                       {
                                           prepared->readPart = std::move (work);
                                           return nlohmann::json();
                                       }
                                       nlohmann::json result;
                                       const std::atomic<bool> cancelled{false};
                                       runWithMessageLoop ([&] (const TaskControl&) { result = work (cancelled); });
                                       return result;
                                   });
    if (added)
        handlers.find (name)->second.longRun = LongRun::fileRead;
    return added;
}

bool CommandDispatcher::runsInBackground (std::string_view method) const
{
    const auto it = handlers.find (method);
    return it != handlers.end() && it->second.longRun != LongRun::none;
}

bool CommandDispatcher::isBackgroundJob (std::string_view method) const
{
    const auto it = handlers.find (method);
    return it != handlers.end() && it->second.longRun == LongRun::job;
}

namespace
{
/** T-213, T-221: tells the log of a fault of the engine, not of the caller. An agent may have been the only one to see
    the answer. */
void logInternalError (const std::string& method, const CommandResult& result)
{
    if (!result.ok() && result.error().code == ErrorCode::internalError)
        juce::Logger::writeToLog ("Vibe DAW: " + juce::String (juce::CharPointer_UTF8 (method.c_str())) + ": " +
                                  juce::String (juce::CharPointer_UTF8 (result.error().message.c_str())));
}
} // namespace

std::optional<CommandResult> CommandDispatcher::dispatchInBackground (std::string_view method,
                                                                      const nlohmann::json& params, AccessLevel access,
                                                                      GestureOwner owner,
                                                                      std::function<void (CommandResult)> done)
{
    JUCE_ASSERT_MESSAGE_THREAD;
    Prepared work;
    {
        const juce::ScopedValueSetter<Prepared*> scope (prepared, &work, nullptr);
        if (auto result = dispatch (method, params, access);
            !result.ok() || (work.longPart == nullptr && work.readPart == nullptr))
            return result;
    }
    const std::string name (method);
    auto finish = [name, done = std::move (done)] (CommandResult result) // not if it was given up
    {
        logInternalError (name, result);
        if (done)
            done (std::move (result));
    };
    if (work.readPart != nullptr)
        reads.start (
            owner, [name, read = std::move (work.readPart)] (const std::atomic<bool>& cancelled)
            { return resultOf (name, [&] { return read (cancelled); }, {}); }, std::move (finish));
    else
        jobs.start (
            owner, [name, run = std::move (work.longPart)] (const TaskControl& control)
            { return resultOf (name, [&] { return run (control); }, {}); }, std::move (finish));
    return std::nullopt;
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

namespace
{
/** T-149: CommandContext::accessLevel() for the time of one command, which others may interrupt. */
class AccessScope
{
public:
    AccessScope (CommandContext& contextToSet, AccessLevel access)
        : context (contextToSet)
        , previous (contextToSet.accessLevel())
    {
        context.setAccessLevel (access);
    }
    ~AccessScope() { context.setAccessLevel (previous); }
    AccessScope (const AccessScope&) = delete;
    AccessScope& operator= (const AccessScope&) = delete;

private:
    CommandContext& context;
    const AccessLevel previous;
};

/** Commands that render the open project, so they need the stretched audio of its warped clips (T-132). */
bool rendersProject (std::string_view method)
{
    return method == schema::commands::ProjectRender::name || method == schema::commands::ExportAudio::name ||
           method == schema::commands::AnalysisAnalyze::name || method == schema::commands::AnalysisMasking::name;
}
} // namespace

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

        // T-132: the request waited while another client replaced the project it was meant for. Commands that work
        // without a project (project.new, project.open, recovery.*, devices, settings) do not depend on it.
        if (const auto expected = commandContext.expectedProjectGeneration();
            expected && *expected != commandContext.projectGeneration() &&
            it->second.spec.project == ProjectRequirement::required)
            return CommandResult::failure (ErrorCode::projectChanged,
                                           std::string (method) +
                                               " was not run: while it waited for warped audio or a tempo, another "
                                               "client opened, created or switched to another project or version");

        if (!params.is_null() && !params.is_object())
            return CommandResult::failure (ErrorCode::invalidParams, "params: expected an object",
                                           nlohmann::json{{"path", "params"}});

        const AccessScope accessScope (commandContext, access);
        auto result = run (it->second, params.is_null() ? nlohmann::json::object() : params);
        logInternalError (it->first, result);
        return result;
    }
    catch (...)
    {
        // Only reachable if building the error itself fails (e.g. out of memory).
        return CommandResult::failure (CommandError{ErrorCode::internalError, "Internal error", nullptr});
    }
}

DuringCommand CommandDispatcher::duringCommand (std::string_view method) noexcept
{
    namespace sc = schema::commands;
    static constexpr std::array live{sc::MixerGetMeters::name, sc::SamplesStopPreview::name, sc::TrackNoteOff::name,
                                     sc::TransportGet::name,   sc::TransportPause::name,     sc::TransportStop::name};
    // Not here: what takes long or runs a message loop of its own (analysis.*, live.getData, version.diff), what
    // changes the running engine (live.watch, track.noteOn, device.openEditor, samples.rescan).
    static constexpr std::array read{sc::AppGetMcpInfo::name,
                                     sc::AudioGetDevices::name,
                                     sc::AutomationGet::name,
                                     sc::AutomationListTargets::name,
                                     sc::ClipGetPeaks::name,
                                     sc::DeviceGetParameter::name,
                                     sc::DeviceListParameters::name,
                                     sc::DeviceListPresets::name,
                                     sc::DrumSynthGetWaveform::name,
                                     sc::EditGetHistory::name,
                                     sc::MidiListInputs::name,
                                     sc::NotesList::name,
                                     sc::PluginsList::name,
                                     sc::ProjectGet::name,
                                     sc::RecoveryList::name,
                                     sc::SamplerGetPeaks::name,
                                     sc::SamplerGetSounds::name,
                                     sc::SamplesGetFolders::name,
                                     sc::SamplesListSubfolders::name,
                                     sc::SamplesSearch::name,
                                     sc::SettingsGet::name,
                                     sc::TrackList::name,
                                     sc::VersionList::name};
    const auto contains = [method] (const auto& names)
    { return std::find (names.begin(), names.end(), method) != names.end(); };
    return contains (live) ? DuringCommand::live : contains (read) ? DuringCommand::read : DuringCommand::no;
}

CommandResult CommandDispatcher::dispatchDuringCommand (std::string_view method, const nlohmann::json& params,
                                                        AccessLevel access) noexcept
{
    JUCE_ASSERT_MESSAGE_THREAD;
    jassert (commandRunning || autosaveHeld); // in an interlude

    try
    {
        namespace sc = schema::commands;
        const auto it = handlers.find (method);
        if (it == handlers.end() || duringCommand (method) == DuringCommand::no)
            return CommandResult::failure (ErrorCode::internalError,
                                           std::string (method) + " cannot run during another command");
        const auto& entry = it->second;
        if (access == AccessLevel::read && entry.spec.mutates)
            return permissionDenied (method);
        if (!params.is_null() && !params.is_object())
            return CommandResult::failure (ErrorCode::invalidParams, "params: expected an object",
                                           nlohmann::json{{"path", "params"}});
        auto* const project = commandContext.project();
        if (entry.spec.project == ProjectRequirement::required && project == nullptr)
            return CommandResult::failure (ErrorCode::noProject, "No project is open; call project.new first");

        const bool takesNoParams = params.is_null() || params.empty();
        if (takesNoParams && project != nullptr)
        {
            if (method == sc::ProjectGet::name)
                return CommandResult::success (*projectSnapshot());
            if (method == sc::TrackList::name)
                return CommandResult::success (nlohmann::json{{"tracks", projectSnapshot()->at ("tracks")}});
            if (method == sc::EditGetHistory::name && committed)
                return CommandResult::success (committed->history);
        }

        // A take is finished by a command of its own (it adds clips), never here: the RPC server holds a stop back
        // then.
        const bool finishedRecording = commandContext.recordingFinishedForCommand();
        commandContext.setRecordingFinishedForCommand (false);
        [[maybe_unused]] const auto actionsBefore =
            project != nullptr ? project->undoManager().getNumActionsInCurrentTransaction() : 0;
        const AccessScope accessScope (commandContext, access);
        auto result = runHandler (entry, params.is_null() ? nlohmann::json::object() : params, {});
        jassert (project == nullptr || project->undoManager().getNumActionsInCurrentTransaction() == actionsBefore);
        commandContext.setRecordingFinishedForCommand (finishedRecording);
        return result;
    }
    catch (...)
    {
        return CommandResult::failure (CommandError{ErrorCode::internalError, "Internal error", nullptr});
    }
}

std::shared_ptr<const nlohmann::json> CommandDispatcher::projectSnapshot()
{
    JUCE_ASSERT_MESSAGE_THREAD;
    if (committed)
        return committed->project;
    if (commandContext.project() == nullptr)
        return nullptr;
    if (snapshot == nullptr)
        snapshot = std::make_shared<const nlohmann::json> (commandContext.project()->snapshot());
    return snapshot;
}

void CommandDispatcher::keepCommittedState()
{
    if (committed || commandContext.project() == nullptr)
        return;
    CommittedState state;
    state.project = projectSnapshot();
    state.history =
        runHandler (handlers.find (schema::commands::EditGetHistory::name)->second, nlohmann::json::object(), {})
            .value();
    committed = std::move (state);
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

namespace
{
/** T-102: what a command call means for open gestures. */
struct GestureCallKind
{
    bool live = false; ///< a gesture's "begin"/"update" call: the dispatcher splits nothing before it
    /** The gesture an "end" call ends (records its own step; split only together with others). */
    std::optional<std::pair<GestureOwner, std::string>> ends;
};

GestureCallKind gestureCallKindOf (const nlohmann::json& params, GestureOwner caller)
{
    const auto it = params.find ("gesture");
    if (it == params.end() || !it->is_object())
        return {};
    const auto phase = it->find ("phase");
    if (phase != it->end() && phase->is_string() && (*phase == "begin" || *phase == "update"))
        return {true, std::nullopt};
    const auto id = it->find ("id");
    if (id != it->end() && id->is_string())
        return {false, std::make_pair (caller, id->get<std::string>())};
    return {};
}
} // namespace

namespace
{
/** T-156: commands that must not see or store previews (Previews.h). */
bool needsProjectWithoutPreviews (const CommandSpec& spec, const nlohmann::json& params)
{
    namespace sc = schema::commands;
    if (spec.undoable)
        return !gestureCallKindOf (params, 0).live; // a live call records nothing about notes
    static constexpr std::array names{sc::EditUndo::name,       sc::EditRedo::name,     sc::ProjectNew::name,
                                      sc::ProjectOpen::name,    sc::ProjectSave::name,  sc::RecoveryRestore::name,
                                      sc::VersionSave::name,    sc::VersionSetAB::name, sc::VersionSwitch::name,
                                      sc::VersionToggleAB::name};
    return std::find (names.begin(), names.end(), spec.name) != names.end();
}

/** T-156: the id of the gesture a call ends, also if the rest of the call is wrong. */
std::optional<std::string> endedGestureId (const nlohmann::json& params)
{
    const auto gesture = params.find ("gesture");
    if (gesture == params.end() || !gesture->is_object() || gesture->value ("phase", nlohmann::json()) != "end")
        return std::nullopt;
    const auto id = gesture->find ("id");
    return id != gesture->end() && id->is_string() ? std::optional (id->get<std::string>()) : std::nullopt;
}
} // namespace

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
    const bool outermost = !commandRunning;
    if (outermost)
        commandContext.restartInterludes();
    auto result = [&]
    {
        const RunningFlag running{commandRunning};
        std::optional<PreviewRegistry::Pause> withoutPreviews; // T-156
        if (!commandContext.previews().empty() && needsProjectWithoutPreviews (entry.spec, params))
            withoutPreviews.emplace (commandContext.previews());
        finishRecordingBefore (entry.spec, params);
        const RecorderCommandScope recorderScope{commandContext};
        auto commandResult = runInTransaction (entry, params);
        if (!commandResult.ok() && !commandContext.previews().empty())
            if (const auto id = endedGestureId (params))
            {
                // T-156: "end" ends the preview also if it fails. The clients that saw it learn that it is gone.
                auto ended = commandContext.previews().removeIf (
                    [&, owner = commandContext.caller()] (const Preview& preview)
                    { return preview.owner == owner && preview.id == *id && preview.method == entry.spec.name; });
                for (auto& method : ended)
                    engineChanges.push_back ({std::move (method), std::nullopt});
            }
        return commandResult;
    }();
    if (outermost)
        committed.reset();
    if (entry.spec.mutates)
        snapshot.reset(); // T-207
    fingerprintAfterLastCommand = undoFingerprint();

    // T-086: autosave counts changes (and drops its recovery copy at once when the project is saved).
    if (result.ok() && entry.spec.mutates)
        commandContext.autosave().noteCommand (commandContext.project(), commandContext.projectGeneration(),
                                               std::chrono::steady_clock::now());
    // T-108: a take the command ended (or started) is recorded for crash recovery right away.
    if (!commandRunning)
    {
        if (takesChangedPending)
            applyTakesChanged();
        if (commandContext.autosave().copyDueNow())
            runAutosave();
    }
    return result;
}

void CommandDispatcher::noteTakesChanged()
{
    if (commandRunning)
    {
        takesChangedPending = true;
        return;
    }
    applyTakesChanged();
}

void CommandDispatcher::applyTakesChanged()
{
    takesChangedPending = false;
    std::optional<PreviewRegistry::Pause> withoutPreviews; // T-156: it may write a recovery copy
    if (!commandContext.previews().empty())
        withoutPreviews.emplace (commandContext.previews());
    // Like runAutosave: only a written copy (its flush reverts its own transaction) may move the between-commands
    // fingerprint; anything else must still trip the check in run().
    if (commandContext.autosave().takesChanged (commandContext.project(), commandContext.projectGeneration()))
        fingerprintAfterLastCommand = undoFingerprint();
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
    if (commandRunning || autosaveHeld)
        return recovery::AutosaveOutcome::idle;
    if (takesChangedPending)
        applyTakesChanged(); // T-108: noted during a command (e.g. a take started inside a nested message loop)
    const bool gesturesOpen = commandContext.gestures().size() > 0;
    const bool previewsOpen = !commandContext.previews().empty();
    const auto tick = [&] (bool wait) {
        return commandContext.autosave().tick (commandContext.project(), commandContext.projectGeneration(), wait, now);
    };
    auto outcome = tick (gesturesOpen || previewsOpen);
    if (outcome == recovery::AutosaveOutcome::waitingForGesture && !gesturesOpen)
    {
        // T-156: a copy is due. Not before that, because taking a preview back each second could be heard.
        const PreviewRegistry::Pause withoutPreviews (commandContext.previews());
        outcome = tick (false);
    }
    // The snapshot (flushedEditXml) reverts its own transaction; keep the between-commands check exact anyway.
    if (outcome == recovery::AutosaveOutcome::written)
        fingerprintAfterLastCommand = undoFingerprint();
    return outcome;
}

std::vector<std::string> CommandDispatcher::closeGesturesOf (GestureOwner owner)
{
    commandContext.gestures().forgetStartValuesOf (owner); // T-124
    auto changed = commandContext.previews().removeIf ([owner] (const Preview& preview)
                                                       { return preview.owner == owner; }); // T-156
    const auto recorded = closeGestures (
        commandContext.gestures().takeIf ([owner] (const OpenGesture& gesture) { return gesture.owner == owner; }));
    changed.insert (changed.end(), recorded.begin(), recorded.end());
    return changed;
}

void CommandDispatcher::releaseLiveNotesOf (GestureOwner owner)
{
    JUCE_ASSERT_MESSAGE_THREAD;
    if (auto* project = commandContext.project())
        project->liveNotes().releaseOwner (owner);
}

void CommandDispatcher::releaseLiveWatchesOf (GestureOwner owner)
{
    JUCE_ASSERT_MESSAGE_THREAD;
    if (auto* project = commandContext.project())
        project->liveWatches().releaseOwner (owner);
}

std::vector<std::string> CommandDispatcher::closeIdleGestures (std::chrono::steady_clock::time_point now,
                                                               std::chrono::milliseconds idle)
{
    auto closed = commandContext.gestures().takeIf ([now, idle] (const OpenGesture& gesture)
                                                    { return now - gesture.lastCall >= idle; });
    for (const auto& gesture : closed)
        commandContext.gestures().keepStartValues (gesture); // T-124
    const auto idleForPreviews = std::max<std::chrono::milliseconds> (idle, previewIdleTimeout);
    auto changed = commandContext.previews().removeIf ([now, idleForPreviews] (const Preview& preview)
                                                       { return now - preview.lastCall >= idleForPreviews; }); // T-156
    const auto recorded = closeGestures (std::move (closed));
    changed.insert (changed.end(), recorded.begin(), recorded.end());
    return changed;
}

std::vector<std::string> CommandDispatcher::closeGestures (std::vector<OpenGesture> gestures)
{
    JUCE_ASSERT_MESSAGE_THREAD;

    std::vector<std::string> recorded;
    snapshot.reset(); // T-207
    auto* const project = commandContext.project();
    if (project == nullptr || gestures.empty())
        return recorded;

    std::erase_if (gestures, [] (const OpenGesture& gesture)
                   { return !gesture.recordUndoStep || gesture.restartPending; }); // nothing to record

    // T-197: oldest start first, each value recorded once (GestureRecording), also if several gestures close together.
    std::stable_sort (gestures.begin(), gestures.end(),
                      [] (const OpenGesture& a, const OpenGesture& b) { return a.startSerial < b.startSerial; });
    model::GestureRecording recording;

    // T-102 / T-107: gestures that stay open are split now, in one step with the closed ones
    // (CommandDispatcher::splitGestures).
    auto split = commandContext.gestures().splittable();
    if (!split.empty())
    {
        std::vector<OpenGesture*> all = split;
        for (auto& gesture : gestures)
            all.push_back (&gesture);
        std::stable_sort (all.begin(), all.end(),
                          [] (const OpenGesture* a, const OpenGesture* b) { return a->startSerial < b->startSerial; });
        const auto done = gesture_support::recordGestureSteps (commandContext, all, recording);
        for (const auto* gesture : done)
            if (std::find (split.begin(), split.end(), gesture) == split.end())
                recorded.push_back (gesture->method);
        // T-107: only split gestures recorded something: the new step still needs its project.changed.
        if (recorded.empty() && !done.empty())
            recorded.push_back (done.front()->method);
        fingerprintAfterLastCommand = undoFingerprint();
        return recorded;
    }

    for (auto& gesture : gestures)
        for (const auto* done : gesture_support::recordGestureSteps (commandContext, {&gesture}, recording))
            recorded.push_back (done->method);
    // Like a command: the next command must not take these steps for asynchronous changes.
    fingerprintAfterLastCommand = undoFingerprint();
    return recorded;
}

void CommandDispatcher::finishRecordingBefore (const CommandSpec& spec, const nlohmann::json& params)
{
    // T-073: the take becomes one undo step of its own, before the command's transaction (like a closed gesture).
    commandContext.setRecordingFinishedForCommand (false);
    auto* const project = commandContext.project();
    if (project == nullptr || !project->recorder().isActive() ||
        !commandEndsRecording (spec.name, params, project->recorder()))
        return;
    finishRecording();
    commandContext.setRecordingFinishedForCommand (true);
}

bool CommandDispatcher::finishRecording()
{
    auto* const project = commandContext.project();
    if (project == nullptr || !project->recorder().isActive())
        return false;

    const PreviewRegistry::Pause withoutPreviews (commandContext.previews()); // T-156: the take is an undo step
    snapshot.reset();                                                         // T-207
    // T-213: what others read while the rest of the command runs has the take.
    const juce::ScopeGuard showTake{[this, keptBefore = committed.has_value()]
                                    {
                                        snapshot.reset();
                                        if (!keptBefore)
                                            committed.reset();
                                    }};
    auto& undoManager = project->undoManager();
    undoManager.beginNewTransaction (juce::String (std::string (schema::commands::TransportRecord::name)));
    try
    {
        // T-213: a long file is hashed while others are served; they read the state before the take.
        if (commandRunning && commandContext.hasInterlude())
        {
            keepCommittedState();
            project->recorder().finishTake ([this] (const std::function<void()>& work)
                                            { commandContext.runInBackground (work); });
        }
        else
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
    if (project == nullptr)
        return;
    const auto changesBefore = engineChanges.size();
    const juce::ScopeGuard forgetSnapshot{[&] // T-207
                                          {
                                              if (engineChanges.size() != changesBefore)
                                                  snapshot.reset();
                                          }};
    // T-132: a stretched copy was finished or failed. Not a change of the saved project: no undo step, no autosave.
    if (auto* warp = project->warpedAudio(); warp != nullptr && warp->takeStateChange())
        engineChanges.push_back (
            {std::string (schema::commands::ClipSetWarp::name),
             schema::ProjectChangeReason{schema::ProjectChangeReasonCode::warpStateChanged,
                                         "The stretched audio of a warped clip changed state (clip.warp.state)."}});
    auto reason = project->recorder().takeUnannouncedChange();
    if (!reason)
        return;
    engineChanges.push_back ({std::string (schema::commands::TransportRecord::name), std::move (reason)});
    fingerprintAfterLastCommand = undoFingerprint();
    commandContext.autosave().noteCommand (project, commandContext.projectGeneration(),
                                           std::chrono::steady_clock::now());
}

bool CommandDispatcher::shouldWaitForStretching (std::string_view method, const nlohmann::json& params, bool firstCheck)
{
    JUCE_ASSERT_MESSAGE_THREAD;
    auto* const project = commandContext.project();
    if (project == nullptr || project->warpedAudio() == nullptr || !rendersProject (method))
        return false;
    // Of analysis.analyze and export.audio. analysis.masking also renders tracks that are not listed.
    std::optional<std::vector<std::string>> trackIds;
    if (const auto ids = params.find ("trackIds");
        ids != params.end() && ids->is_array() && method != schema::commands::AnalysisMasking::name)
    {
        trackIds.emplace();
        for (const auto& id : *ids)
            if (id.is_string())
                trackIds->push_back (id.get<std::string>());
    }
    return project->warpedAudio()->shouldWaitBeforeRender (trackIds, firstCheck);
}

namespace
{
/** T-133: finds the audio files whose tempo a request needs. Invalid params add nothing: the command reports them. */
class FilesToDetect
{
public:
    explicit FilesToDetect (CommandContext& context)
        : edit (context.project() != nullptr ? &context.project()->edit() : nullptr)
    {
    }

    void addFor (std::string_view method, const nlohmann::json& params)
    {
        namespace sc = schema::commands;
        if (!params.is_object())
            return;
        if (method == sc::EditBatch::name && commands == nullptr)
        {
            const auto list = params.find ("commands");
            // Without the limit a request could keep the message thread busy; such a batch fails anyway.
            if (list == params.end() || !list->is_array() || list->size() > maxBatchCommands)
                return;
            commands = &*list;
            followed.assign (commands->size(), false);
            for (std::size_t index = 0; index < commands->size(); ++index)
                addFor (methodOf (index), paramsOf (index));
            return;
        }
        const bool detects = method == sc::AnalysisDetectTempo::name;
        if (!detects && method != sc::ClipSetWarp::name)
            return;
        if (const auto path = text (params, "filePath"); detects && !path.empty())
        {
            addPath (path);
            return;
        }
        // T-212: a reference to a boolean can be true; one to a tempo is a tempo.
        const auto enabled = params.value ("enabled", nlohmann::json());
        if (!detects && (!(enabled == true || isBatchReference (enabled)) ||
                         !params.value ("sourceBpm", nlohmann::json()).is_null()))
            return;
        // An earlier command of a batch may switch the warp off, so there a warped clip counts, too.
        addClip (params, commands != nullptr ? commands->size() : 0, detects || commands != nullptr);
    }

    std::vector<juce::File> files;

private:
    static std::string text (const nlohmann::json& params, const char* name)
    {
        const auto found = params.find (name);
        return found != params.end() && found->is_string() ? found->get<std::string>() : std::string();
    }

    std::string methodOf (std::size_t index) const
    {
        const auto& command = (*commands)[index];
        return command.is_object() ? text (command, "method") : std::string();
    }

    const nlohmann::json& paramsOf (std::size_t index) const
    {
        static const nlohmann::json none = nlohmann::json::object();
        const auto& command = (*commands)[index];
        const auto found = command.is_object() ? command.find ("params") : command.end();
        return command.is_object() && found != command.end() && found->is_object() ? *found : none;
    }

    void addPath (const std::string& path)
    {
        if (!path.empty() && !model::absolutePathProblem (path))
            files.emplace_back (juce::String::fromUTF8 (path.data(), static_cast<int> (path.size())));
    }

    static const nlohmann::json* find (const nlohmann::json& params, const char* name)
    {
        const auto found = params.find (name);
        return found != params.end() ? &*found : nullptr;
    }

    /** Adds the file of the clip that params.clipId names. T-212: a reference in a batch leads to the clip it was made
        from or to the file it is imported from, over as many commands as it takes. Every command is followed once per
        request, and only one before `limit`. */
    void addClip (const nlohmann::json& params, std::size_t limit, bool alsoWarped)
    {
        if (edit == nullptr)
            return;
        const auto* from = find (params, "clipId");
        while (from != nullptr && !from->is_string())
        {
            const auto source = referencedCommand (*from);
            if (!source || *source >= limit || followed[*source])
                return;
            followed[*source] = true;
            limit = *source;
            const auto& sourceParams = paramsOf (*source);
            if (methodOf (*source) == schema::commands::ClipImportAudio::name)
            {
                // Not if it is a reference: no command of a batch returns an absolute path (ADR T-212-2).
                addPath (text (sourceParams, "filePath"));
                return;
            }
            from = find (sourceParams, "clipId");
            if (from == nullptr)
                addAll();
        }
        if (from == nullptr)
            return;
        auto* const clip = model::findAudioClip (*edit, from->get<std::string>());
        if (clip != nullptr && (alsoWarped || !model::warpSourceBpm (*clip)))
            files.push_back (clip->getOriginalFile());
    }

    /** The result lists whole tracks (track.duplicate, track.move, ...): it can be any clip of the project or batch. */
    void addAll()
    {
        if (std::exchange (allAdded, true))
            return;
        for (auto* const track : model::arrangementTracks (*edit))
            for (auto* const item : track->getClips())
                if (auto* const clip = dynamic_cast<tracktion::WaveAudioClip*> (item))
                    files.push_back (clip->getOriginalFile());
        for (std::size_t index = 0; index < commands->size(); ++index)
            if (methodOf (index) == schema::commands::ClipImportAudio::name)
                addPath (text (paramsOf (index), "filePath"));
    }

    tracktion::Edit* const edit;
    const nlohmann::json* commands = nullptr; ///< of the batch
    std::vector<bool> followed;               ///< per command of the batch: addClip() was there
    bool allAdded = false;
};
} // namespace

model::TempoDetections::Hold CommandDispatcher::holdTemposFor (std::string_view method, const nlohmann::json& params)
{
    JUCE_ASSERT_MESSAGE_THREAD;
    FilesToDetect needed (commandContext);
    needed.addFor (method, params);
    return commandContext.tempoDetections().hold (needed.files);
}

std::vector<EngineChange> CommandDispatcher::takeEngineChanges()
{
    JUCE_ASSERT_MESSAGE_THREAD;
    if (!commandRunning)
        collectEngineChanges();
    return std::exchange (engineChanges, {});
}

void CommandDispatcher::splitGestures (const std::optional<std::pair<GestureOwner, std::string>>& ends)
{
    auto split = commandContext.gestures().splittable();
    // A gesture's own "end" records its step itself; it is split only together with others (see OpenGesture).
    const bool othersOpen =
        std::any_of (split.begin(), split.end(), [&ends] (const OpenGesture* gesture)
                     { return !ends || gesture->owner != ends->first || gesture->id != ends->second; });
    if (!othersOpen)
        return;
    snapshot.reset(); // T-207
    model::GestureRecording recording;
    gesture_support::recordGestureSteps (commandContext, split, recording);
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

    // T-102 / T-107: an undo step recorded while a gesture is open would refer to the gesture's live state (an
    // automation curve's points, a fader's live value); the gesture's step so far comes first, as a step of its own
    // (OpenGesture). A gesture's live calls record nothing, so nothing is split here for them; one that has to create
    // what it changes does record a step, and mixer.adjust (T-124) then splits the other gestures itself first
    // (gesture_support::splitOpenGestures). edit.undo and edit.redo split too (re-review R1): undoing or redoing an
    // earlier step under the gesture's live points would replay that step's index-based changes on a lane they do not
    // describe. So edit.undo first records the gesture's change so far and undoes exactly that (the gesture restarts
    // from the restored lane at its next call), and edit.redo finds the redo history dropped by that new step. The
    // split runs before the handler, so an undoable command that then fails or changes nothing still splits (re-review
    // R2): the gesture becomes one undo step more, and undo stays exact.
    const bool splitsGestures =
        spec.undoable || spec.name == schema::commands::EditUndo::name || spec.name == schema::commands::EditRedo::name;
    if (splitsGestures && project != nullptr && commandContext.gestures().size() > 0)
        if (const auto kind = gestureCallKindOf (params, commandContext.caller()); !kind.live)
            splitGestures (kind.ends);

    if (undoManager != nullptr)
        undoManager->beginNewTransaction (spec.undoable ? juce::String (spec.name) : juce::String());

    // Reverts whatever the command recorded in its transaction (only valid while the project is unchanged).
    // The save point is not told: the undo history is as before. JUCE may bring back redo steps that an
    // earlier command dropped (its stash, see model::SavePoint); edit.redo and edit.getHistory ignore them.
    const auto rollBack = [undoManager, project]
    {
        if (undoManager == nullptr)
            return;
        undoManager->undoCurrentTransactionOnly();
        model::applyLoopToPlayHead (project->edit()); // T-198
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
    auto batch = params.get<schema::EditBatchParams>();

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
    if (context.hasInterlude())
        keepCommittedState();
    /** T-207: the graph that plays is built anew once, after the batch. A request for it is lost if Tracktion's timers
        (in an interlude) or a command get to it before, so it is made again. */
    struct GraphHold
    {
        explicit GraphHold (tracktion::Edit& editToHold)
            : edit (editToHold)
            , hold (std::in_place, editToHold.getTransport())
        {
        }
        ~GraphHold()
        {
            hold.reset();
            edit.restartPlayback();
        }
        GraphHold (const GraphHold&) = delete;
        GraphHold& operator= (const GraphHold&) = delete;

        tracktion::Edit& edit;
        std::optional<tracktion::TransportControl::ReallocationInhibitor> hold;
    };
    const GraphHold graphHold (project.edit());

    project.undoManager().setCurrentTransactionName (
        juce::String (batch.label.value_or (std::string (schema::commands::EditBatch::name))));

    std::vector<BatchStep> done;
    done.reserve (entries.size());
    ReferenceUse referenceUse; // T-212
    for (std::size_t index = 0; index < entries.size(); ++index)
    {
        const auto& entry = *entries[index];
        auto subParams = std::move (batch.commands[index].params).value_or (nlohmann::json::object());
        // T-101: a live gesture is a sequence of calls, each applied at once; it cannot be part of one batch.
        if (subParams.is_object() && subParams.contains ("gesture") && !subParams.at ("gesture").is_null())
        {
            const auto path = "params.commands[" + std::to_string (index) + "].params.gesture";
            throw CommandFailure (ErrorCode::invalidParams,
                                  path + ": gestures cannot be batched (send each call of a gesture on its own)",
                                  nlohmann::json{{"index", index}, {"method", entry.spec.name}, {"path", path}});
        }
        const auto subResult = [&]
        {
            std::vector<ResolvedReference> references; // T-212
            try
            {
                references = resolveBatchReferences (subParams, done, entries.size(), referenceUse);
            }
            catch (const CommandFailure& failure)
            {
                return CommandResult::failure (failure.code, failure.what(), failure.data);
            }
            auto outcome = runHandler (entry, subParams, {});
            if (outcome.ok() || references.empty())
                return outcome;
            auto error = outcome.error();
            explainBatchReference (error, references);
            return CommandResult::failure (std::move (error));
        }();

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

        // Later commands must see the settled state, as they would between separate commands. What only serves playback
        // is settled once, by runInTransaction() (T-207).
        project.settleBetweenBatchCommands();
        done.push_back ({entry.spec.name, subResult.value()});
        // T-207. At the end of the batch in any case: the graph follows, in one piece.
        if (!context.letOthersRun (index + 1 == entries.size()))
            throw CommandFailure (ErrorCode::internalError, "edit.batch was given up: the engine is shutting down");
    }

    schema::EditBatchResult result;
    result.results.reserve (done.size());
    for (auto& step : done)
        result.results.push_back (std::move (step.result));
    return nlohmann::json (result);
}

CommandResult CommandDispatcher::runHandler (const Entry& entry, const nlohmann::json& params,
                                             const std::function<void()>& rollBackOnFailure)
{
    return resultOf (entry.spec.name, [&] { return entry.handler (commandContext, params); }, rollBackOnFailure);
}

CommandResult CommandDispatcher::resultOf (const std::string& name, const std::function<nlohmann::json()>& run,
                                           const std::function<void()>& rollBackOnFailure)
{
    const auto rollBack = [&rollBackOnFailure]
    {
        if (rollBackOnFailure)
            rollBackOnFailure();
    };

    try
    {
        return CommandResult::success (run());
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
        return CommandResult::failure (ErrorCode::internalError, name + " failed: " + error.what());
    }
    catch (...)
    {
        rollBack();
        return CommandResult::failure (ErrorCode::internalError, name + " failed");
    }
}
} // namespace vibe::commands
