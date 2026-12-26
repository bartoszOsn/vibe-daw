#pragma once

#include "vibe/McpInfo.h"
#include "vibe/analysis/AnalysisOutputs.h"
#include "vibe/commands/AccessLevel.h"
#include "vibe/commands/BackgroundJobs.h"
#include "vibe/commands/CommandResult.h"
#include "vibe/commands/FileReads.h"
#include "vibe/commands/Gestures.h"
#include "vibe/commands/Previews.h"
#include "vibe/model/AudioPeaks.h"
#include "vibe/model/DevicePresets.h"
#include "vibe/model/Project.h"
#include "vibe/model/TempoDetections.h"
#include "vibe/plugins/PluginScanner.h"
#include "vibe/recovery/Autosave.h"
#include "vibe/samples/PreviewPlayer.h"
#include "vibe/samples/SampleLibrary.h"
#include "vibe/schema/Commands.h"

#include <atomic>
#include <chrono>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace vibe::commands
{
/** State shared by command handlers: the engine, the open project (if any) and engine-owned caches. */
class CommandContext final
{
public:
    explicit CommandContext (tracktion::Engine& engineToUse)
        : trackEngine (engineToUse)
        , sampleFolders (engineToUse)
        , samplePreviews (engineToUse)
    {
    }

    [[nodiscard]] tracktion::Engine& engine() noexcept { return trackEngine; }

    /** The open project, or nullptr. */
    [[nodiscard]] model::Project* project() noexcept { return openProject.get(); }

    /** The open project; throws CommandFailure(noProject) when there is none. */
    [[nodiscard]] model::Project& requireProject();

    /** Replaces (and destroys) the open project. Ends its live watches (T-127, takeEndedLiveWatches()). */
    void setProject (std::unique_ptr<model::Project> newProject);

    /** T-108: given to every project set from now on as its recorder's takes-changed callback
        (model::Recorder::setTakesChangedCallback); the CommandDispatcher sets it. */
    void setTakesChangedHandler (std::function<void()> handler) { takesChangedHandler = std::move (handler); }

    /** T-086: counts project replacements (setProject), so autosave can tell a new project from the old one. */
    [[nodiscard]] std::uint64_t projectGeneration() const noexcept { return generation; }

    /** T-086: autosave settings and recovery files (vibe/recovery/Autosave.h). */
    [[nodiscard]] recovery::AutosaveManager& autosave() noexcept { return autosaveManager; }

    /** Waveform peak summaries by audio file (clip.getPeaks, T-023); kept across projects. */
    [[nodiscard]] model::AudioPeakCache& peakCache() noexcept { return peaks; }

    /** T-133: the tempo of audio files (analysis.detectTempo, clip.setWarp); kept across projects. */
    [[nodiscard]] model::TempoDetections& tempoDetections() noexcept { return tempos; }

    /** Engine-owned folder for analysis output files such as spectrogram PNGs (analysis.analyze, T-063); deleted
        with this context (engine exit). */
    [[nodiscard]] analysis::AnalysisOutputs& analysisOutputs() noexcept { return analysisFiles; }

    /** How plugins.scan runs its scanner child processes (T-039). Tests that do not run inside the engine
        executable point workerExecutable at it. */
    [[nodiscard]] plugins::ScannerOptions& pluginScanner() noexcept { return scannerOptions; }

    /** The user's sample folders and the index of their files (samples.*, T-148); kept across projects. */
    [[nodiscard]] samples::SampleLibrary& sampleLibrary() noexcept { return sampleFolders; }

    /** T-149: plays files at the output without the project (samples.startPreview); kept across projects. */
    [[nodiscard]] samples::PreviewPlayer& previewPlayer() noexcept { return samplePreviews; }

    /** Folders device.listPresets searches for .vstpreset files (T-042): the platform's standard VST3 preset
        folders. Tests replace them with their own folder so they do not depend on the machine. */
    [[nodiscard]] std::vector<juce::File>& vst3PresetRoots() noexcept { return presetRoots; }

    /** TCP port of the RPC server that serves this dispatcher, 0 if none (app.getMcpInfo, T-099). Set by
        rpc::RpcServer::start() and reset by stop(). */
    [[nodiscard]] int rpcPort() const noexcept { return servedRpcPort; }
    void setRpcPort (int port) noexcept { servedRpcPort = port; }

    /** Where app.getMcpInfo looks for the MCP server entry (T-099); tests replace it. */
    [[nodiscard]] McpServerLookup& mcpServerLookup() noexcept { return mcpLookup; }

    /** T-044: notes where a parameter change made in a plugin's editor window started (normalized 0..1), so the
        device.setParameter call that records the finished gesture (parameterGestureCommand) restores this value
        on undo. If a start is already noted for the parameter (an earlier gesture whose command has not run yet),
        the earlier one is kept, so the one command covers both gestures. */
    void noteParameterGestureStart (const std::string& deviceId, const std::string& parameterId, float normalized);

    /** Removes and returns the noted gesture start of the parameter (see noteParameterGestureStart). */
    [[nodiscard]] std::optional<float> takeParameterGestureStart (const std::string& deviceId,
                                                                  const std::string& parameterId);

    /** T-101: the open live control gestures of the open project (Gestures.h); cleared with the project. */
    [[nodiscard]] GestureRegistry& gestures() noexcept { return openGestures; }

    /** T-156: the open previews of the open project (Previews.h); cleared with the project. */
    [[nodiscard]] PreviewRegistry& previews() noexcept { return openPreviews; }

    /** T-127: the live watches that ended since the last call because their target or their project went away. Call
        between commands. */
    [[nodiscard]] std::vector<model::LiveWatches::Ended> takeEndedLiveWatches();

    /** T-101: who runs the current command (gesture ids, T-125 live notes and T-127 live watches are per caller).
       rpc::RpcServer sets the client id around each command; 0 otherwise. */
    [[nodiscard]] GestureOwner caller() const noexcept { return currentCaller; }
    void setCaller (GestureOwner caller) noexcept { currentCaller = caller; }

    /** T-149: the access level of the caller of the current command, for commands that are allowed on read-only
        connections but may do less there. Set by the dispatcher. */
    [[nodiscard]] AccessLevel accessLevel() const noexcept { return currentAccess; }
    void setAccessLevel (AccessLevel level) noexcept { currentAccess = level; }

    /** T-132: the projectGeneration() a request was meant for, if it waited before it runs. A command that needs an
        open project (ProjectRequirement::required) fails with project_changed if another one is open now.
        rpc::RpcServer sets it around each command. */
    [[nodiscard]] std::optional<std::uint64_t> expectedProjectGeneration() const noexcept { return expectedGeneration; }
    void setExpectedProjectGeneration (std::optional<std::uint64_t> generationToExpect) noexcept
    {
        expectedGeneration = generationToExpect;
    }

    /** T-189: the dispatcher finished a recording right before the current command, on its behalf (the transport ran
        until then). transport.stop needs it to tell "stop the take" from "stop while stopped". */
    [[nodiscard]] bool recordingFinishedForCommand() const noexcept { return finishedRecording; }
    void setRecordingFinishedForCommand (bool finished) noexcept { finishedRecording = finished; }

    /**
        T-207: lets a long command be interrupted by other work of the message thread. `interlude` runs that work for a
        moment (rpc::RpcServer: other clients' reading requests, stop and pause, meters, the window) and returns false
        when the engine is shutting down. Without one, commands are never interrupted (tests, tools).
    */
    using Interlude = std::function<bool()>;
    void setInterlude (Interlude interludeToRun) { interlude = std::move (interludeToRun); }

    /** Shortest time between two interludes; with the length of a single step it bounds how long others wait. */
    static constexpr std::chrono::milliseconds interludeInterval{15};

    /** Command handlers, between two steps of a long command: runs an interlude if the last one, or the start of the
        command, is interludeInterval ago. The project does not change meanwhile (the RPC server holds back every
        command that changes it), but Tracktion's timers and other messages run. `now`: a step that can take long
        follows, do not wait for the interval. False: the engine is shutting down, give up. */
    [[nodiscard]] bool letOthersRun (bool now = false);

    /** Command handlers: runs `work` (files, no project or JUCE message-thread calls) on another thread and interludes
        until it is done. Without an interlude it runs right here. Rethrows what `work` throws. */
    void runInBackground (const std::function<void()>& work);

    /** The dispatcher, when a client's command starts. */
    void restartInterludes() noexcept { lastInterlude = std::chrono::steady_clock::now(); }
    [[nodiscard]] bool hasInterlude() const noexcept { return interlude != nullptr; }
    /** The dispatcher: called before the first change of a command that has interludes. */
    void setBeforeInterludes (std::function<void()> callback) { beforeInterludes = std::move (callback); }

    /** T-104, tests only: called by version.switch / version.setAB / version.toggleAB right after the target version
        was loaded and before the open project is replaced, so tests can make a version load slow. */
    std::function<void()> versionLoadedHookForTests;

    /** T-106: the phases of a version switch (version.switch / version.setAB / version.toggleAB), in this order. */
    enum class VersionSwitchPhase
    {
        requested,        ///< the command started; the play head was anchored
        loaded,           ///< the target version is loaded (after versionLoadedHookForTests)
        changesKept,      ///< unversioned changes were saved as an automatic version (if any)
        oldStopped,       ///< the resume position is computed and the old Edit is stopped
        replaced,         ///< the old project is destroyed and the new one is open
        contextAllocated, ///< the new Edit's playback context and graph exist (only when resuming playback)
        playStarted,      ///< PlaybackController::playFrom returned (only when resuming playback)
    };

    /** T-106, tests and diagnostics only: called at each VersionSwitchPhase (message thread), so tests can log when
        each phase of a slow switch happened. */
    std::function<void (VersionSwitchPhase)> versionSwitchPhaseHookForTests;

    /** Calls versionSwitchPhaseHookForTests, if set. */
    void noteVersionSwitchPhase (VersionSwitchPhase phase) const
    {
        if (versionSwitchPhaseHookForTests)
            versionSwitchPhaseHookForTests (phase);
    }

private:
    tracktion::Engine& trackEngine;
    std::unique_ptr<model::Project> openProject;
    model::AudioPeakCache peaks;
    model::TempoDetections tempos; // T-133
    analysis::AnalysisOutputs analysisFiles;
    plugins::ScannerOptions scannerOptions;
    std::vector<juce::File> presetRoots = model::standardVst3PresetRoots();
    int servedRpcPort = 0;
    McpServerLookup mcpLookup;
    std::map<std::pair<std::string, std::string>, float> parameterGestureStarts; // (deviceId, parameterId)
    GestureRegistry openGestures;
    PreviewRegistry openPreviews; // T-156
    GestureOwner currentCaller = 0;
    AccessLevel currentAccess = AccessLevel::full;           // T-149
    std::vector<model::LiveWatches::Ended> endedLiveWatches; // T-127: of replaced projects
    bool finishedRecording = false;                          // recordingFinishedForCommand()
    std::uint64_t generation = 0;
    std::optional<std::uint64_t> expectedGeneration; // T-132
    std::function<void()> takesChangedHandler;       // T-108
    Interlude interlude;                             // T-207
    std::function<void()> beforeInterludes;          // T-207
    std::chrono::steady_clock::time_point lastInterlude;
    recovery::AutosaveManager autosaveManager;
    samples::SampleLibrary sampleFolders;  // T-148
    samples::PreviewPlayer samplePreviews; // T-149
};

/** Whether a command needs an open project. Undoable commands always do. */
enum class ProjectRequirement
{
    required,
    none,
};

/** Metadata of a registered command. */
struct CommandSpec
{
    std::string name;
    bool undoable = false;
    ProjectRequirement project = ProjectRequirement::required;
    /** True if the command can change project state (schema flag `mutates`; implied by undoable). After a
        successful mutating command the RPC server broadcasts `project.changed`. */
    bool mutates = false;
};

/** T-207: whether a command may run in the middle of another one (CommandContext::letOthersRun()). */
enum class DuringCommand
{
    no,   ///< it changes something, takes long, or runs a message loop itself: waits for the command to end
    read, ///< reads; keeps its place behind changes that its own client sent before
    live, ///< reads or ends playback; overtakes everything
};

/** T-073/T-110: a change the engine made to the project on its own, between commands (one project.changed each). */
struct EngineChange
{
    std::string cause;                                 ///< project.changed cause, e.g. transport.record
    std::optional<schema::ProjectChangeReason> reason; ///< project.changed reason
};

/**
    Executes commands by name: the single entry point for every state change and query
    (UI and MCP via RPC, tests directly). See docs/ARCHITECTURE.md §3.

    - Every command in the generated schema registry (vibe::schema::commandRegistry) has a handler,
      registered with registerHandler<Cmd>() so params/result types and the undoable flag come
      from the schema. A test enforces that no schema command lacks a handler; at runtime a missing
      handler yields `not_implemented`.
    - Undoable commands run in their own undo transaction (named after the command), so one command
      is one undo step. A failing undoable command rolls back its partial changes.
    - Before an undoable command's transaction is closed, the project's pending asynchronous Tracktion
      follow-up changes are performed synchronously (model::Project::settlePendingChanges()), so they are
      part of that command's undo step instead of becoming a separate step later, when the message loop
      runs between two commands. Debug builds assert if undo actions still appear between two commands.
    - Non-undoable commands also start a fresh transaction, so they can never merge changes into the
      previous command's undo step. If a non-undoable handler records undo actions anyway, its changes
      are reverted and the command fails with `internal_error` (a handler bug).
    - edit.batch runs a list of undoable commands inside its own single transaction (one undo step);
      the first failure rolls back the whole batch and is reported with data.index / data.method.
    - dispatch() never throws: every failure is returned as a structured CommandError.

    Threading: construct, dispatch and destroy on the JUCE message thread only. Must be destroyed
    before the tracktion::Engine it uses.
*/
class CommandDispatcher final
{
public:
    /** JSON handler: receives params (always an object) and returns the result JSON. May throw;
        dispatch() converts exceptions into error results. */
    using Handler = std::function<nlohmann::json (CommandContext&, const nlohmann::json& params)>;

    /** T-213: the long part of a command, with its result as JSON. */
    using LongPart = std::function<nlohmann::json (const TaskControl&)>;

    /** T-149: the same for a command that only reads a file (FileReads::Work, but it may throw like a handler). */
    using ReadPart = std::function<nlohmann::json (const std::atomic<bool>& cancelled)>;

    /** Creates a dispatcher with all built-in command handlers and no open project. */
    explicit CommandDispatcher (tracktion::Engine& engine);
    ~CommandDispatcher();

    CommandDispatcher (const CommandDispatcher&) = delete;
    CommandDispatcher& operator= (const CommandDispatcher&) = delete;

    /** Runs a command. `params` may be null (treated as {}) or an object. Never throws.
        With `access` = AccessLevel::read, a command whose spec `mutates` (schema flag, implied by undoable)
        is refused with `permission_denied` (data.method) before its params are even parsed (T-024). */
    [[nodiscard]] CommandResult dispatch (std::string_view method, const nlohmann::json& params = nullptr,
                                          AccessLevel access = AccessLevel::full) noexcept;

    /** T-207: whether `method` may run in the middle of another command. */
    [[nodiscard]] static DuringCommand duringCommand (std::string_view method) noexcept;

    /**
        T-207: runs such a command (duringCommand() is not `no`) while another one is interrupted. It joins neither the
        running command's undo transaction nor starts one. project.get, track.list and edit.getHistory answer with the
        state before the running command, so nobody takes a half-done batch for the project. Everything else reads what
        is there now: details of single tracks, clips and devices can be those of a batch that is not finished, or that
        fails. The RPC server also calls it right after a batch, before project.changed: everybody reads the result
       then.
    */
    [[nodiscard]] CommandResult dispatchDuringCommand (std::string_view method, const nlohmann::json& params,
                                                       AccessLevel access) noexcept;

    /** T-207: the project.get result, or nullptr if no project is open; during a command that was interrupted, the one
        from before it. Kept until the project changes, so that a batch need not take one before it starts. */
    [[nodiscard]] std::shared_ptr<const nlohmann::json> projectSnapshot();

    /** T-207: no autosave while the result lives (runAutosave() does nothing; the timer tries again later). For the
        interludes after a batch: a copy of a large project would make others wait longer still. */
    [[nodiscard]] juce::ScopedValueSetter<bool> holdAutosave() { return {autosaveHeld, true}; }

    /** Registers the handler of schema command `Cmd` (a vibe::schema::commands:: trait). Params are parsed
        strictly with the generated from_json (errors become invalid_params); the result is serialized with
        the generated to_json. */
    template <typename Cmd>
    void registerHandler (std::function<typename Cmd::Result (CommandContext&, const typename Cmd::Params&)> handler,
                          ProjectRequirement requirement = ProjectRequirement::required)
    {
        [[maybe_unused]] const bool added =
            addHandler (CommandSpec{std::string (Cmd::name), Cmd::undoable, requirement, Cmd::mutates},
                        [fn = std::move (handler)] (CommandContext& context, const nlohmann::json& params)
                        {
                            const auto typedParams = params.template get<typename Cmd::Params>();
                            return nlohmann::json (fn (context, typedParams));
                        });
        jassert (added); // each schema command has exactly one handler
    }

    /**
        T-213: registers a command whose long part runs in the background. `prepare` runs like a handler (on the message
        thread, between other commands): it checks the params and copies what the rest needs. What it returns does the
        long part on a thread of its own, while other commands run and may change or replace the project: it must not
       use the CommandContext or the project except through what `prepare` copied. It may throw like a handler.
    */
    template <typename Cmd>
    void registerBackgroundHandler (std::function<std::function<typename Cmd::Result (const TaskControl&)> (
                                        CommandContext&, const typename Cmd::Params&)>
                                        prepare,
                                    ProjectRequirement requirement = ProjectRequirement::required)
    {
        static_assert (!Cmd::undoable, "the long part cannot change the project");
        [[maybe_unused]] const bool added = addBackgroundHandler (
            CommandSpec{std::string (Cmd::name), Cmd::undoable, requirement, Cmd::mutates},
            [fn = std::move (prepare)] (CommandContext& context, const nlohmann::json& params) -> LongPart
            {
                return [work = fn (context, params.template get<typename Cmd::Params>())] (const TaskControl& control)
                { return nlohmann::json (work (control)); };
            });
        jassert (added);
    }

    /**
        T-149: the same for a command that reads a file and needs nothing else. What `prepare` returns runs as one of
        fileReads(): it does not wait for renders and has a time limit. It must own all it uses, as it may outlive the
        engine.
    */
    template <typename Cmd>
    void
    registerFileReadHandler (std::function<std::function<typename Cmd::Result (const std::atomic<bool>& cancelled)> (
                                 CommandContext&, const typename Cmd::Params&)>
                                 prepare,
                             ProjectRequirement requirement = ProjectRequirement::required)
    {
        static_assert (!Cmd::mutates, "it only reads");
        [[maybe_unused]] const bool added = addFileReadHandler (
            CommandSpec{std::string (Cmd::name), Cmd::undoable, requirement, Cmd::mutates},
            [fn = std::move (prepare)] (CommandContext& context, const nlohmann::json& params) -> ReadPart
            {
                return [work = fn (context, params.template get<typename Cmd::Params>())] (
                           const std::atomic<bool>& cancelled) { return nlohmann::json (work (cancelled)); };
            });
        jassert (added);
    }

    /** T-213: whether `method` was registered with registerBackgroundHandler() or registerFileReadHandler(). dispatch()
        runs such a command to its end, with the message loop; dispatchInBackground() returns before. */
    [[nodiscard]] bool runsInBackground (std::string_view method) const;

    /** T-149: whether `method` is one of those that run one after another as backgroundJobs(). */
    [[nodiscard]] bool isBackgroundJob (std::string_view method) const;

    /** T-213: starts such a command: dispatch() of its first part, then a background job or file read of `owner`.
       `done` gets the result later, on the message thread; never if the job is cancelled. Returns the result if nothing
       was started: a failure, or that of a command without a long part (then `done` is not called). */
    [[nodiscard]] std::optional<CommandResult> dispatchInBackground (std::string_view method,
                                                                     const nlohmann::json& params, AccessLevel access,
                                                                     GestureOwner owner,
                                                                     std::function<void (CommandResult)> done);

    /** T-213: the renders and analyses that run now. */
    [[nodiscard]] BackgroundJobs& backgroundJobs() noexcept { return jobs; }

    /** T-149: the files that are read now. */
    [[nodiscard]] FileReads& fileReads() noexcept { return reads; }

    /** Registers a command that is not part of the schema (tests, internal tooling). Not exposed in
        the generated TS/MCP types. Returns false (and registers nothing) if the name is a schema
        command or already registered. */
    bool registerCustomCommand (CommandSpec spec, Handler handler);

    /** True if a handler is registered for `method`. */
    [[nodiscard]] bool hasHandler (std::string_view method) const;

    /** True if `method` is a registered command that can change project state (CommandSpec::mutates). */
    [[nodiscard]] bool isMutating (std::string_view method) const;

    /** Names of all registered commands, sorted. */
    [[nodiscard]] std::vector<std::string> registeredCommands() const;

    [[nodiscard]] CommandContext& context() noexcept { return commandContext; }

    /**
        T-101: closes abandoned live control gestures (see Gestures.h): every open gesture of `owner` (its connection
        closed), or every gesture without a call since `now` - `idle`. Each one records its single undo step (from
        the value before the gesture to its current value) in a transaction of its own named after the command that
        opened it, as if it had been ended. Returns the commands of the gestures that recorded an undo step (one
        project.changed each); T-107: if only other open gestures that were split recorded a step, the command of
        the first of them. Call between commands only (not from inside a running command).
        T-156: previews (Previews.h) of `owner`, or idle for previewIdleTimeout, are taken back without an undo step;
        their commands are returned, too.
    */
    std::vector<std::string> closeGesturesOf (GestureOwner owner);

    /** T-125: stops the live notes (track.noteOn, track.playNote) of a client whose connection closed. */
    void releaseLiveNotesOf (GestureOwner owner);

    /** T-127: ends the live watches (live.watch) of a client whose connection closed. */
    void releaseLiveWatchesOf (GestureOwner owner);

    /**
        T-086: turns on autosave with the engine's state folder `stateFolder` (settings file and recovery entries,
        recovery::AutosaveManager::enable) and starts a 1 s message-thread timer that calls runAutosave(). Without it
        nothing is autosaved (tests, tools). vibe-engine --headless and the desktop app call it with the engine's
        settings folder. `recoveryParent`: the folder of Recovery/ (recovery::defaultRecoveryParent; `stateFolder` if
        not given). Destroying the dispatcher writes a final copy of unsaved changes (AutosaveManager::shutdown).
    */
    void enableAutosave (const juce::File& stateFolder, const juce::File& recoveryParent = {});

    /** T-086: one autosave tick (recovery::AutosaveManager::tick) for the open project; skipped (idle) while a
        command runs (e.g. inside an offline render's nested dispatch loop). The timer calls it; tests may too. */
    recovery::AutosaveOutcome
    runAutosave (std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now());
    std::vector<std::string> closeIdleGestures (std::chrono::steady_clock::time_point now,
                                                std::chrono::milliseconds idle = gestureIdleTimeout);

    /**
        T-073: changes the engine made on its own between commands since the last call, one project.changed each
        (cause and, T-110, reason): a take Tracktion ended by itself (reason recordingStopped: one undo step
        transport.record of its own; devicesChanged: a device-list rebuild discarded it) or a recording whose
        deferred start failed (recordStartFailed: recording.active became false); T-132: a warped clip whose stretched
       audio changed state (cause clip.setWarp, reason warpStateChanged). See model::Recorder::takeUnannouncedChange.
       The RPC server calls it from its timer and broadcasts them.
    */
    std::vector<EngineChange> takeEngineChanges();

    /** T-132: true if `method` (with `params`, an object) renders warped clips whose stretched audio will be ready
        within the wait limit. The RPC server then keeps the request and runs other clients' commands; the command
        itself would wait too, but block everything. `firstCheck`: also tries failed stretches again. */
    [[nodiscard]] bool shouldWaitForStretching (std::string_view method, const nlohmann::json& params, bool firstCheck);

    /** T-133: starts to detect the tempos of the audio files that `method` (with `params`, an object) needs. The RPC
        server keeps the request as above until they are finished, and holds them until it has run, so that none is
        forgotten in between. */
    [[nodiscard]] model::TempoDetections::Hold holdTemposFor (std::string_view method, const nlohmann::json& params);

private:
    enum class LongRun
    {
        none,
        job,      ///< T-213: see registerBackgroundHandler()
        fileRead, ///< T-149: see registerFileReadHandler()
    };
    struct Entry
    {
        CommandSpec spec;
        Handler handler;
        LongRun longRun = LongRun::none;
    };
    /** What a command with a long part prepared; one of them is set. */
    struct Prepared
    {
        LongPart longPart;
        ReadPart readPart;
    };

    bool addHandler (CommandSpec spec, Handler handler);
    bool addBackgroundHandler (CommandSpec spec,
                               std::function<LongPart (CommandContext&, const nlohmann::json& params)> prepare);
    bool addFileReadHandler (CommandSpec spec,
                             std::function<ReadPart (CommandContext&, const nlohmann::json& params)> prepare);
    std::vector<std::string> closeGestures (std::vector<OpenGesture> gestures);
    /** T-102 / T-107: before an ordinary undo step: records the step so far of every open gesture (OpenGesture) as
        one undo step of its own. `ends` (the gesture the command ends) is split only
        together with other gestures. */
    void splitGestures (const std::optional<std::pair<GestureOwner, std::string>>& ends);
    CommandResult run (const Entry& entry, const nlohmann::json& params);
    CommandResult runInTransaction (const Entry& entry, const nlohmann::json& params);
    /** T-073: finishes a recording in progress (its own undo step) if the command would end it. */
    void finishRecordingBefore (const CommandSpec& spec, const nlohmann::json& params);
    /** T-073: finishes a recording in progress as its own undo step transport.record; true if it added one. */
    bool finishRecording();
    /** T-073: takes a change the recorder made between commands into engineChanges (and the autosave count). */
    void collectEngineChanges();
    /** T-108: the recorder's audio takes in progress changed (model::Recorder::setTakesChangedCallback): tells
        autosave now, or after the running command (it writes a recovery copy, which needs a fresh undo transaction). */
    void noteTakesChanged();
    /** T-108: passes a noted takes change to autosave (between commands only). */
    void applyTakesChanged();
    CommandResult runHandler (const Entry& entry, const nlohmann::json& params,
                              const std::function<void()>& rollBackOnFailure);
    /** Runs a handler and turns what it throws into a failure, after `rollBackOnFailure`. Any thread. */
    static CommandResult resultOf (const std::string& name, const std::function<nlohmann::json()>& run,
                                   const std::function<void()>& rollBackOnFailure);
    /** T-207: before a command that may be interrupted changes anything: keeps what readers get meanwhile. */
    void keepCommittedState();
    /** edit.batch (T-028): runs undoable commands in the caller's undo transaction, all-or-nothing. */
    nlohmann::json runBatch (CommandContext& context, const nlohmann::json& params);

    /** Undo history shape when the last command finished; compared when the next one starts to detect
        undo actions recorded in between (asynchronous Edit changes). */
    struct UndoFingerprint
    {
        const model::Project* project = nullptr;
        int undoSteps = 0;
        int redoSteps = 0;
        int actionsInCurrentTransaction = 0;

        bool operator== (const UndoFingerprint&) const = default;

        /** True if no undo action was recorded since `earlier` was taken (robust against Tracktion's
            UndoTransactionTimer starting a new, empty transaction in between). */
        [[nodiscard]] bool unchangedSince (const UndoFingerprint& earlier) const noexcept;
    };
    [[nodiscard]] UndoFingerprint undoFingerprint();

    CommandContext commandContext;
    std::map<std::string, Entry, std::less<>> handlers;
    Prepared* prepared = nullptr; ///< T-213: where dispatchInBackground() wants what the command prepares
    UndoFingerprint fingerprintAfterLastCommand;
    std::shared_ptr<const nlohmann::json> snapshot; ///< T-207: see projectSnapshot(); nullptr: not known
    /** T-207: what readers get while the running command is interrupted. */
    struct CommittedState
    {
        std::shared_ptr<const nlohmann::json> project;
        nlohmann::json history;
    };
    std::optional<CommittedState> committed;
    bool commandRunning = false;                // T-086: no autosave inside a command
    bool autosaveHeld = false;                  // T-207: see holdAutosave()
    bool takesChangedPending = false;           // T-108: see noteTakesChanged()
    std::vector<EngineChange> engineChanges;    // T-073: see takeEngineChanges()
    std::unique_ptr<juce::Timer> autosaveTimer; // T-086
    FileReads reads;                            // T-149
    BackgroundJobs jobs;                        // T-213; destroyed first
};
} // namespace vibe::commands
