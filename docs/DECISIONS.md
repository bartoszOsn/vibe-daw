# Decisions (ADR log)

Format (skill `record-decision`): newest at the bottom. `PM approval` = yes / no (autonomous) / pending.

---

## ADR-001: License GPLv3
- Date: 2026-12-18 · PM approval: yes
- Context: Tracktion Engine is GPLv3 or commercial; JUCE 8 is AGPLv3 or commercial. The product is free for now.
- Decision: the whole project is open source under GPLv3.
- Consequence: all dependencies must be GPLv3-compatible. Closed-source later would require commercial licenses.

## ADR-002: Engine stack C++20 + JUCE 8 + Tracktion Engine
- Date: 2026-12-18 · PM approval: yes
- Context: need VST3 hosting, recording, low-latency audio, arrangement model, rendering.
- Decision: C++20, JUCE 8, Tracktion Engine as the model/playback/render engine.
- Alternatives: own engine on JUCE (months of extra work), Rust (immature VST3 hosting).

## ADR-003: Web UI (React + TypeScript) in a native WebView
- Date: 2026-12-18 · PM approval: yes
- Context: AI agents must be able to test the UI themselves. Native JUCE UI could only be tested via desktop control.
- Decision: UI in React + TypeScript, hosted in WebView2/WKWebView; the same UI runs in a browser against a headless engine for Playwright tests. Audio stays native.

## ADR-004: MCP server as a separate TypeScript process
- Date: 2026-12-18 · PM approval: yes
- Context: no official C++ MCP SDK; AI clients launch local MCP servers over stdio.
- Decision: `mcp-server/` in TypeScript (official SDK), talks to the engine over localhost WebSocket JSON-RPC using the same command layer as the UI.
- Consequence: ChatGPT (remote MCP only) is out of MVP scope.

## ADR-005: Platforms
- Date: 2026-12-18 · PM approval: yes
- Decision: Windows primary (PM tests manually), macOS secondary (CI build + automated tests only). Agents develop on Linux.

## ADR-006: Agent workflow on native Claude Code features
- Date: 2026-12-18 · PM approval: yes
- Decision: orchestrator runs as the main session (`claude --agent orchestrator`); developer, reviewer, tester are subagents in `.claude/agents/`; procedures as skills in `.claude/skills/`; rules enforced by hooks in `.claude/settings.json` and a git pre-commit hook. No external orchestration frameworks, no experimental agent teams.
- Worktrees are created by `scripts/worktree.sh` from `develop`, because the native `isolation: worktree` branches from the default branch (`main`).
- Integration branch `develop`; `main` only via PM-merged PRs.

## ADR-007: Documentation language
- Date: 2026-12-18 · PM approval: no (autonomous)
- Decision: `docs/PRD.md` in Polish (owned by the PM). All other docs, backlog, code and commits in English. Communication with the PM in Polish.

## ADR-008: Non-functional requirements in PRD §8 are assumptions
- Date: 2026-12-18 · PM approval: pending
- Context: PRD §8 (performance, autosave, crash safety) was drafted by the agent, not stated by the PM.
- Decision: treat them as targets; ask the PM to confirm (see PROGRESS "Questions for PM").

## ADR-009: Build dependency pinning and fetching (T-001)
- Date: 2026-12-18 · PM approval: no (autonomous)
- Context: T-001 needs exact, reproducible JUCE + Tracktion versions that fetch on any machine and CI.
- Decision: Tracktion Engine v3.2.0 (commit 0a5f4e6a) and JUCE at the commit TE v3.2.0's submodule points to (8.0.6, 19edd538), both via vendored CPM v0.43.2. TE's own `modules/juce` submodule (SSH URL) is disabled with `GIT_CONFIG submodule.modules/juce.update=none`; JUCE is fetched separately over https. The three pins change together. JUCE + TE are compiled once into static `vibe_engine_lib`; `vibe-engine` is a JUCE console app. Engine flags: no web browser, no curl, no JACK, VST3/AU hosting on. Linux deps installed by `scripts/setup.sh` (Ubuntu 24.04+, CMake ≥ 3.25, clang-format ≥ 16). Version single source: `project(VibeDAW VERSION 0.1.0)`.
- Alternatives: GitHub archive URLs (blocked by the agent proxy); recursive submodule fetch (fails without SSH keys).
- Consequence: set `CPM_SOURCE_CACHE=$HOME/.cache/CPM` to share downloads between worktrees. The agent sandbox rewrites `git@github.com:` to https via GIT_CONFIG_* env; test fetches with `GIT_CONFIG_COUNT=0`.

## ADR-010: Commit task status changes immediately
- Date: 2026-12-18 · PM approval: no (autonomous)
- Context: `scripts/worktree.sh merge` refuses when develop has uncommitted changes, and an uncommitted `in_progress` status is invisible to a new session.
- Decision: the orchestrator commits (and pushes) each backlog status change on develop right away (`chore(T-NNN): start` etc.).

## ADR-011: Unit test harness (T-002)
- Date: 2026-12-18 · PM approval: no (autonomous)
- Decision: Catch2 v3.9.1 (commit 644821ce, BSL-1.0) via CPM, only when `VIBE_BUILD_TESTS=ON` (default). Test binary `vibe-tests` in `tests/`, cases registered with `catch_discover_tests(DISCOVERY_MODE PRE_TEST)`. Headless `tracktion::Engine` construction works on Linux without audio device or display (automatic device setup off).
- Consequence: Tracktion's default property storage writes `~/.config/VibeDAWTests`; a no-op storage for tests may be added later. Shared headless-engine test helper to be extracted when a second test needs it.

## ADR-012: Headless engine host and offline render (T-006)
- Date: 2026-12-18 · PM approval: no (autonomous)
- Decision: `vibe::EngineHost` owns `tracktion::Engine` and never opens an audio/MIDI device by itself (settings folder configurable for tests). `vibe-engine --headless` runs a JUCE message loop; SIGINT/SIGTERM exit 0, a second signal force-quits. `vibe::renderToWav` uses Tracktion's `EditRenderer::render`; defaults 48 kHz, 32-bit float, stereo master, no dither; empty edits render silence. Result struct, no exceptions.
- Consequence: `renderToWav` must run on the message thread and spins a nested dispatch loop, so T-007 must serialize commands around renders (no mutation of the Edit during a render). An explicit null/offline audio device for live transport is left to T-016. Catch2 tests have a 120 s CTest timeout.

## ADR-013: Command schema and code generation (T-004)
- Date: 2026-12-18 · PM approval: no (autonomous)
- Context: ARCHITECTURE §9 assumed Node-based codegen; C++ needs JSON (de)serialization.
- Decision: one JSON file per command in `schema/commands/` (name, description, undoable, mcp, params, result) plus shared `schema/types/`. Generator `schema/codegen/generate.py` (Python 3.10+, stdlib) runs from CMake (CONFIGURE_DEPENDS glob) and writes C++ (`vibe::schema` library, build dir) and TS (`@vibe-daw/schema`, `schema/ts/generated/`, gitignored) atomically, only when changed. C++ JSON: nlohmann/json v3.12.0 (MIT). Registry sorted by command name (static_assert). Parsing is strict and throws `vibe::schema::SchemaError` with a JSON path; optional `null` = absent; integral floats accepted for integers. pnpm 10.28.0, TypeScript 5.9.3 strict.
- Alternatives: Node generator (would make the C++ build need Node); juce::var (verbose, ties schema to JUCE).
- Consequence: T-005 dispatcher must catch SchemaError/json exceptions and return structured errors. TS JSON Schemas do not allow `null` for optionals; T-010 must handle that if it validates input. On Visual Studio the generator may rerun each build (cheap).

## ADR-014: CI runner policy (private repo, limited Actions minutes)
- Date: 2026-12-18 · PM approval: yes (Q2)
- Decision: Linux and Windows build + test on every push to `develop` and on PRs; macOS only on PRs to `main` and manual `workflow_dispatch`. T-003 AC2 changed accordingly by the PM's decision.
- Alternatives: public repo (unlimited minutes); macOS on every push (paid minutes).

## ADR-015: Command dispatcher semantics (T-005)
- Date: 2026-12-18 · PM approval: no (autonomous)
- Decision: `vibe::commands::CommandDispatcher::dispatch(method, params)` is `noexcept`, runs on the message thread, returns ok+result or error {code, message, data}. Codes: `unknown_command`, `invalid_params` (data.path), `no_project`, `not_implemented`, `internal_error`. Handlers registered from generated schema traits; a test enforces a handler for every schema command and an AC3 undo case for every undoable command. Every command runs in a fresh Tracktion undo transaction named after the command; a failing undoable command is rolled back; a non-undoable command that leaves undo actions is reverted and returns `internal_error`. `vibe::model::Project` owns the Edit; track ids are Tracktion EditItemIDs. Debug test builds abort on any JUCE assertion (Catch2 listener, `JUCE_LOG_ASSERTIONS=1`).
- Consequence: T-009 must add real track kinds (all tracks report "audio" now). `Project::createEmpty` pre-creates Tracktion's SCENES state to avoid an undo assertion. MSVC abort dialog in the assertion listener must be suppressed in T-003. Assertions outside a test case don't fail the binary.

## ADR-016: Golden render comparison (T-013)
- Date: 2026-12-18 · PM approval: no (autonomous)
- Decision: `tests/support/GoldenCompare` compares a render with `tests/goldens/<name>.wav`: equal only if sample rate, channels and length match, no NaN/Inf, max abs sample diff ≤ 1e-4 and RMS of the difference ≤ -85 dBFS (margin above 16-bit LSB). Missing/differing goldens are (re)written only with `VIBE_UPDATE_GOLDENS=1` exactly; a matching golden is never rewritten; non-finite renders are never recorded; unsafe names rejected. Goldens small (16-bit, short, mono where possible), `*.wav binary` in .gitattributes.

## ADR-017: T-003 merged before final verification
- Date: 2026-12-18 · PM approval: no (autonomous)
- Context: T-003 AC2 can only be observed on runs of `develop` itself.
- Decision: CI tasks are reviewed, then merged to develop with status still `in_progress`; the tester verifies the develop and `workflow_dispatch` runs afterwards and only then is the task marked done. A follow-up made dependency fetching robust: `vibe_fetch_git_commit()` fetches each dependency with `git fetch --depth 1 <repo> <sha>` (3 retries, HEAD verified, cached at `<CPM_SOURCE_CACHE>/<name>/git-<sha12>`); CI retries configure up to 3 times. Windows CI uses a Ninja + MSVC preset with /Z7 for ccache. Actions pinned to major tags. JUCE pin 19edd538 is 8.0.6+19 commits (not a tag).

## ADR-018: WebSocket JSON-RPC server (T-007)
- Date: 2026-12-18 · PM approval: no (autonomous)
- Decision: IXWebSocket v11.4.6 (BSD-3, commit 2efe037c, no TLS/zlib). Server binds 127.0.0.1, default port 7653, `--port 0` = ephemeral, prints `VIBE_RPC_PORT=<n>`. Peers must be loopback; Host must be localhost/127.0.0.1/[::1]; Origin absent or localhost-like (to be narrowed to the app's own origins in T-011/T-012). JSON-RPC 2.0: -32700/-32600 (batches rejected)/-32601/-32602/-32603, -32001 no_project, -32002 not_implemented, `error.data.code` = dispatcher code. Requests are queued and run one at a time on the message thread (re-entrancy guard for nested render loops). Each client has its own sender thread and bounded outbound queue (8 MiB → close 1008); inbound messages > 4 MiB → 1009; ≤ 1024 pending requests / 32 MiB per client. Every connection is closed at most once. Schema gains a required `mutates` flag and `schema/notifications/`; `project.changed` = `{cause, version, project?}` after every successful mutating command. Headless engine starts with an empty project.
- Consequence: IXWebSocket buffers a whole frame before the size check. On Windows, tests check only that the engine exits after terminate().

## ADR-019: Tests must not share temp/settings files across processes
- Date: 2026-12-18 · PM approval: no (autonomous)
- Context: review of T-007 saw rare JUCE temp-file assertions when several `vibe-tests` processes run in parallel (`ctest -j`), from tests/support/TestEngine.h.
- Decision: follow-up task T-018 gives every test process its own temp/settings directory.

## ADR-020: Project folder format and save/open (T-008)
- Date: 2026-12-18 · PM approval: no (autonomous)
- Decision: a project is a folder `<name>.vibe/` with `vibe.json` (`{format:"vibe-project", formatVersion:1, appVersion}`, written first), `project.tracktionedit` (Edit XML) and `audio/`; `versions/` reserved for M4. Each file is written to a temp file and renamed. Paths must be absolute (POSIX and Windows rules; `~`, `C:x`, `\x` rejected) and end in `.vibe`. Save refuses non-empty foreign folders and other Vibe projects (except the project's own folder); a folder with only our own files counts as an interrupted save. `project.save {path?}` / `project.open {path}` are non-undoable, `mutates: true`, `mcp: true`. Open validates the whole snapshot against the schema (all tempo/time-signature changes, NaN), keeps track ids, clears undo history; a failed open leaves the current project open. Error codes: `no_path` -32003, `not_found` -32004, `invalid_project` -32005, `io_error` -32006 (data.path). `Project` gains optional `name`, `path`.
- Consequence: save-as does not copy audio yet (no audio import exists). Old-format Edit files are not converted.

## ADR-021: Backlog decomposition for M1–M4 (T-014)
- Date: 2026-12-18 · PM approval: no (autonomous)
- Context: PRD §4 had to be split into tasks of ≤ 1 day of agent work, each testable on Linux headless.
- Decision: 74 new tasks T-019..T-092 (M1 22, M2 21, M3 10, M4 21) plus seeds T-015..T-017. Assumptions:
  - `mutates` rule: a command is `mutates: true` if it changes the project, writes a file at a caller-chosen path, changes engine settings or devices, or starts/stops transport or recording (e.g. `project.render`, `export.audio`, `version.save/switch/setAB/toggleAB`, `plugins.scan`, `audio.setDevice`, `midi.setInputEnabled`, `track.setArmed`, `transport.play/stop/setPosition/setLoop/setMetronome/record`). So a T-024 `read` connection can only query and analyse. Writing into engine-owned temp or cache folders (spectrogram PNGs, peak caches, audition renders) does not count; opening a plugin editor window does not count. Each task states the flag for its commands.
  - Offline render as a command: `project.render {path, range}` (T-089, M1) writes the master to a WAV; the scripted MCP scenarios and T-072 use it; `export.audio` (T-083) builds on it.
  - Live audio: headless mode and tests use a real-time null audio device (T-090, own thread paced by a monotonic clock, overrun counter); the desktop app opens the system default output, falling back to the null device (T-091). Device selection comes in T-070.
  - Recording progress is exposed by `transport.get.recording` and a `transport.recordingProgress` notification (T-073/T-074), so the recording UI needs no extra command.
  - CI cost (ADR-014): the open-source plugin check (T-043) and the performance benchmark (T-051, `linux-release` build) run only on a schedule and on `workflow_dispatch`.
  - Command-first: every feature is an engine command (schema + handler + undo test + RPC) in its own task; UI tasks come after and only call existing commands; MCP tools follow from `mcp: true`. T-025 adds a check that every command called by the UI is `mcp: true` (PRD §8 "every UI operation via MCP").
  - Musical time in commands is in beats (quarter notes, `number`, 0 = song start); levels in dB, pan -1..1. Developers of T-015/T-016 may refine this in their own ADR.
  - Audio clips: WAV/AIFF/FLAC import, content-addressed in `audio/`; no warping/time-stretch, no MIDI file import, no automation recording, no clip overdub — not in PRD §4.
  - PRD §3 autonomy levels = engine-enforced per-connection access `full`/`read` (T-024), as ARCHITECTURE §7 requires.
  - Test VST3 plugins (`VibeTestSynth`, `VibeTestGain`, `VibeTestCrash`) are built from source in `tests/plugins/`; the open-source plugin check (T-043) downloads a pinned GPL-compatible plugin (candidate Surge XT, GPLv3, free) in CI only; under CLAUDE.md rule 7 this needs no PM approval.
  - Plugin GUIs exist only in the desktop app; headless returns `not_supported` (T-044).
  - "Ears" render a track as its clips + devices + fader, excluding sends and the master chain; a set of tracks is the sum; the master is the full mix. Band edges, LUFS (BS.1770-4) and text-description rules are fixed in T-060/T-061/T-064. No analysis panel in the UI (PRD asks for ears for the agent; PM question proposed).
  - Recording is tested with a file-backed audio input and a virtual MIDI input behind `--test-devices` (T-069); real hardware only in PM manual checks.
  - Versioning switch/A-B first saves unsaved edits as an automatic version, so nothing is lost; switching clears undo history.
  - MP3 via libmp3lame (LGPL-2.0-or-later, GPLv3-compatible, ARCHITECTURE §4); MP3 patents have expired. LAME has no CMake build, so its build is a separate task (T-092): pinned source tarball with SHA-256, built as a separate shared library linked dynamically, license text shipped, compliance in `docs/THIRD_PARTY.md`. No PM approval needed under CLAUDE.md rule 7.
  - PRD §8 items stay assumptions (ADR-008, PM Q1): T-051 benchmark uses provisional thresholds (release build: offline ≥ 4× real time, 0 overruns in 30 s for 16 tracks); T-086 autosave is `needs_decision` until Q1 is answered; out-of-process plugin crash isolation is not planned (architecture change, needs the PM).
  - One real-AI scenario per milestone (T-037, T-058, T-068, T-088) run by the tester, not in CI; T-037 builds the shared harness. One scripted MCP Vitest scenario per milestone (T-036, T-057, T-067, T-087).
  - Seed T-016 gains `transport.setTimeSignature` (needed by the arrangement ruler), depends on T-090 and states its `mutates` flags; other seeds unchanged.
  - Measurable DSP targets: compressor AC uses the static curve (4:1 over 20 dB = 15 ± 1.5 dB gain reduction, T-046); band analysis uses FFT 8192, Hann, 50 % overlap and fractional bin weighting at band edges (T-061).
- Consequence: ready immediately after M0: T-090 (then T-016), T-038, T-060, T-061, T-062, T-092 (pure DSP/plugin/build tasks parallelize with M1). PM questions on autosave, plugin crash isolation, an analysis UI panel and benchmark thresholds are listed in docs/reports/T-014.md.

## ADR-022: Track model and deferred Tracktion changes (T-009)
- Date: 2026-12-18 · PM approval: no (autonomous)
- Decision: track kind is our metadata `vibeKind="midi"|"audio"` on the track ValueTree (missing = audio); Tracktion only has AudioTrack. Default names "MIDI n"/"Audio n" (smallest free n). Names 1–64 chars, stored exactly as given; "Track <n>" names are rejected because Tracktion rewrites them asynchronously. `track.create` index 0..count, `track.move` index 0..count-1; no-op rename/move adds no undo step. `track.list` is a query. Errors: `track_not_found` -32007 (data.trackId), `limit_exceeded` -32010 (data {what, limit}). The dispatcher calls `Project::settlePendingChanges()` (TrackList sort + `Edit::dispatchPendingUpdatesSynchronously()`) at the end of every successful undoable command inside its transaction, and after project.open; a debug-only undo-step fingerprint asserts that no undo steps appear between commands.
- Consequence: any new deferred Tracktion change that trips the assertion must be settled in `settlePendingChanges()`. Unit tests that involve undo must pump the message loop between commands (`vibe::test::pumpMessageLoop`). New tracks have no default volume/pan plugins (mixer task revisits).

## ADR-023: T-010 AC3 verified without a model session
- Date: 2026-12-18 · PM approval: yes (Q6)
- Decision: agent containers have no signed-in Claude Code, so T-010 AC3 is "README `claude mcp add` in a fresh config → `claude mcp list` shows Connected, plus the Vitest MCP-client tests". Real-AI scenario tasks (per milestone) must account for this: they need an API key or a PM-run step.

## ADR-024: Browser UI skeleton (T-011)
- Date: 2026-12-18 · PM approval: no (autonomous)
- Decision: `ui/` = Vite 8 + React 19 + TS strict, ESLint/Prettier inside `ui/`. UI state comes only from the engine: `project.get` on (re)connect, then `project.changed` snapshots. Typed browser JSON-RPC client (`ui/src/engine/rpcClient.ts`) with 30 s call timeout and reconnect backoff 250 ms → 5 s. Engine URL from `?engine=`, `VITE_ENGINE_URL`, default ws://127.0.0.1:7653. Playwright `@playwright/test` 1.63.0 pinned to the pre-installed Chromium; e2e global setup runs a headless engine with an isolated HOME/temp; report screenshots are written to docs/reports only with `VIBE_UPDATE_SCREENSHOTS=1`. CI Linux job runs ui lint/format/typecheck and e2e.
- Consequence: T-012 must narrow the engine's Origin policy to the WebView origin plus the dev server.

## ADR-025: MCP server (T-010)
- Date: 2026-12-18 · PM approval: no (autonomous)
- Decision: `mcp-server/` (`@vibe-daw/mcp-server`) uses `@modelcontextprotocol/sdk` 1.32.3 low-level `Server` (tool schemas are plain JSON Schema), stdio, bundled by esbuild to `dist/main.js`. Every schema command with `mcp: true` is a tool named `<verb>_<noun>` (camel→snake; `list` pluralises the noun), collisions fail at startup. inputSchema = resolved params schema, outputSchema/structuredContent for object results, `readOnlyHint` for queries. Engine errors → `isError` results with `{error:{code,message,data}}`; unknown tool → McpError InvalidParams; `null` optionals stripped. Engine via `--engine-url`/`VIBE_ENGINE_URL` (default ws://127.0.0.1:7653) or `--spawn-engine <path>` (engine started with `--port 0 --exit-on-stdin-eof`; killed on server exit; after a crash the next call gets `engine_exited` and one shared restart). Request timeout 55 s → `engine_timeout`. Engine gained `--exit-on-stdin-eof`.
- Consequence: Vitest tests run via pnpm and CI (Linux), not ctest.

## ADR-026: MIDI clips and notes (T-015)
- Date: 2026-12-18 · PM approval: no (autonomous)
- Decision: positions in beats (clip start/length rounded to 1e-9 beats in reports; notes stored in beats relative to the clip's content start). `project.get` lists clips per track `{id, trackId, kind, name, start, length, noteCount, notesHash}`; notes only via `notes.list` (`notesHash` lets clients cache). Overlapping clips on a track are rejected (`clip_overlap` -32011; touching allowed, 1e-6 beats) — Ableton-style overwrite/trim may come later. MIDI clips only on midi tracks. Note ids `n<k>` unique per clip, stored as `vibeNoteId` with `vibeNextNoteId` on the clip, surviving undo and save/open. Errors `clip_not_found` -32008, `note_not_found` -32009. `settlePendingChanges()` also sorts clips with a copy of Tracktion v3.2.0's private `ClipList::sortClips` (re-check on Tracktion upgrades; drift trips the debug stray-undo assertion).
- Consequence: tempo changes must keep beat positions (added to T-016). Clips with offsets/loops from foreign Edits are reported relative to content start.

## ADR-027: Real-time null audio device (T-090)
- Date: 2026-12-19 · PM approval: no (autonomous)
- Decision: `vibe::audio::NullAudioDevice` (engine/audio) is a JUCE AudioIODevice with 0 inputs / 2 outputs driven by its own thread that paces blocks against absolute deadlines (`epoch + n*period`); it catches up with back-to-back blocks when late by up to max(8 periods, 50 ms), otherwise restarts its timeline (counted as a resync). Counters: callbacks, overruns (callback > one period), xruns, resyncs. `EngineHostOptions::audioDevice` is `none` (default, offline only) or `nullRealtime` (48 kHz / 256); only `vibe-engine --headless` uses `nullRealtime`. System audio device types are not registered (`addSystemAudioIODeviceTypes()` returns false) until T-091. The thread asks for real-time priority and falls back to the highest normal priority.
- Consequence: Tracktion's DeviceManager now runs its periodic MIDI rescan, which rebuilds playback contexts and can stop a transport started just before it; T-016 must handle this (wait or disable rescan headless) and test `track.create` during playback. Update (Windows CI fix): Tracktion v3.2.0 `DeviceManager::initialise()` overwrites its own 5 ms initial rescan with the 4 s check timer, so the first full MIDI update ran on the first `track.create` and stopped playback. EngineHost now calls `rescanMidiDeviceList()` again right after `initialise()`, so the device list settles at start-up; afterwards only real hardware changes rebuild contexts. PlaybackController restarts stay as a fallback; the realtime test asserts `restarts == 0`. Open minors from review (docs/reports/T-090.md): close() can exceed 500 ms only at extreme configs (8192 @ 8 kHz); EngineHost leaves the device open on a rate/buffer mismatch error (main exits, so harmless) — fix in T-091.

## ADR-028: Desktop shell and narrowed engine Origin policy (T-012)
- Date: 2026-12-19 · PM approval: no (autonomous; WebView2 SDK is BSD-3-Clause, GPLv3-compatible)
- Decision: `app/` builds `VibeDAW` (JUCE GUI app, `juce::WebBrowserComponent`: WebView2 on Windows, WKWebView on macOS) with EngineHost + CommandDispatcher + RpcServer in-process. The built `ui/dist` is copied next to the executable (`ui/`, or `Contents/Resources/ui` on macOS) and served from disk via JUCE's resource provider (path-traversal checks in `app/core/UiResources.cpp`); the UI talks to the engine only over WebSocket JSON-RPC, and sends the shell a one-way `vibeShell` status event (used by `--smoke-test`). Port 7653 by default (fallback to a free port), so the MCP server's default URL reaches a running app. Engine Origin policy (closes the ADR-018/024 TODO): no Origin, exact `https://juce.backend` / `juce://juce.backend`, `http://` and `ws://` on loopback (any port, for Vite/Playwright). `JUCE_WEB_BROWSER=1` is compiled into the engine library on Windows/macOS (JUCE modules compile once). Microsoft.Web.WebView2 1.0.1901.177 fetched from nuget.org at configure time (license text checked; optional `VIBE_WEBVIEW2_SHA512`). The app sets `WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS` to disable Chromium local/private-network-access checks (only if unset; process-wide, navigation outside the bundled UI is blocked). App is opt-in on Linux (`-DVIBE_BUILD_APP=ON`, needs webkit2gtk-4.1).
- Consequence: residual risk that any local `http://localhost:*` page can drive the engine; restrict http loopback origins to dev/test builds later. Follow-ups from review (docs/reports/T-012.md): pin the WebView2 SHA-512 from the first Windows CI log, per-version WebView2 cache folder, append (not skip) the browser-args workaround. macOS smoke test is not run on CI (AC2 is Windows only).

## ADR-029: Built-in synth and device.addInstrument (T-017)
- Date: 2026-12-19 · PM approval: no (autonomous)
- Decision: the default built-in instrument is Vibe's own Tracktion plugin `vibe::audio::BuiltinSynthPlugin` (type `vibeSynth`, display name "Synth": polyBLEP saw + sine, fixed 3 kHz SVF low-pass, linear ADSR, 16 voices, oldest-voice stealing), registered as a Tracktion built-in plugin type in EngineHost. Not Tracktion 4OSC, because 4OSC starts every oscillator at a phase from a clock-seeded `static juce::Random` (tracktion_engine v3.2.0 `utilities/tracktion_Oscillators.cpp`), which makes golden renders impossible. `device.addInstrument {trackId, kind?: "builtin", pluginId?: "synth"}` → `{device, replacedDeviceId?}`; one instrument per MIDI track, a second call replaces it in place as one undo step. `Track.devices` in `project.get` lists `[{id, kind, pluginId, name}]` (id = EditItemID, stable across save/open), only for devices in Vibe's built-in table.
- Consequence: ARCHITECTURE "Tracktion internal plugins first" has an exception for instruments that must render deterministically. T-045's mention of 4OSC refers to this synth. Open minors (docs/reports/T-017.md): instrument lookup matches any synth plugin in foreign Edits (revisit in T-040/T-041); voice stealing cuts instantly. Goldens' cross-platform match is confirmed by Windows/macOS CI.

## ADR-030: Transport model (T-016)
- Date: 2026-12-19 · PM approval: no (autonomous)
- Decision: `transport.setTempo`, `setTimeSignature`, `setLoop` are undoable project state; `play`, `stop`, `setPosition` are not undoable; all but `transport.get` are `mutates: true` and broadcast `project.changed` (cause `transport.*`); no separate transport notification yet. Every transport command returns `TransportState {playing, position, positionSeconds, tempoBpm, timeSignature, loop}`; `playing` is the real play-head state (Tracktion playing and play head running), not the play request. A beat is always a quarter note (`lengthOfOneBeatDependsOnTimeSignature()` = false). Tempo range 20–999 BPM, written directly to the tempo ValueTree because `TempoSetting::setBpm` clamps to 300 (Tracktion's `TempoSetting::set()` and legacy loader still clamp to 20–300; future tempo-map work must avoid them). Tempo changes keep clip/note/loop/playhead beat positions via `EditTimecodeRemapperSnapshot`. Loop is stored in beats (`vibeLoopStart`/`vibeLoopLength` on the TRANSPORT tree, undoable) and `LoopTimeSync` derives Tracktion's seconds loop points; new projects: loop off, 0–16 beats, min length 0.25 beats. Stop keeps the playhead where it stopped. `model::PlaybackController` restarts a transport that Tracktion stopped on its own (MIDI rescan / context rebuild, ADR-027), gives up after 10 failed restarts in a row; `ScopedSuspend` marks deliberate stops (offline render via `renderToWav(Project&)` stops playback for good and clears the request); a rendering Edit or one without a playback context counts as deliberate.
- Consequence: T-089 `project.render` must use `renderToWav(Project&)`. Future freeze/render/track-routing commands must wrap Tracktion calls in `ScopedSuspend` (review minor 7, docs/reports/T-016.md).

## ADR-031: Local IXWebSocket patch, non-blocking server sends (T-007 follow-up)
- Date: 2026-12-19 · PM approval: no (autonomous; IXWebSocket is BSD-3, modified copy allowed, upstream notice must ship with binaries)
- Decision: IXWebSocket v11.4.6 server connections use blocking sends, so our per-client sender thread polled the socket while the network thread polled it too; on Windows (`WSAEventSelect`) that cancels the network thread's read selection and the connection stops reading requests (Windows CI hang/timeout in T-007 tests). CMake copies `IXWebSocketTransport.cpp` into the build tree with `_blockingSend = true` → `false` (configure fails if the line is not found exactly once) and builds that copy. The sender thread hands IXWebSocket the next message only while `bufferedAmount()` < 1 MiB, re-checking every 2 ms. Supersedes the "unmodified IXWebSocket / blocking sender" note in ADR-018.
- Consequence: per-client memory bound is 8 MiB queue + ~1 MiB plus one message in IXWebSocket. Re-check the patch whenever the IXWebSocket pin changes. Confirmation on Windows CI pending (several T-007 runs).

## ADR-032: Note editing semantics (T-019)
- Date: 2026-12-19 · PM approval: no (autonomous)
- Decision: `Note.muted` is a required field (Tracktion note mute; `notesHash` adds it only for muted notes, so existing hashes are unchanged). `notes.update {clipId, notes:[{id, pitch?, start?, length?, velocity?, muted?}]}` validates everything before changing anything. `notes.quantize {clipId, grid (beats, 1e-6..64), strength 0..1, quantizeEnds?, noteIds?}` uses grid lines on the song timeline (Ableton-like), grid index rounded to 1e-9 then halfway goes to the later line, starts clamped to the clip start, ends keep at least one grid step; moved values rounded to 1e-9 beats. `notes.transpose` (-127..127) rejects out-of-range results (`invalid_params`, `data.noteId`) rather than clamping. `noteIds` omitted = all notes, empty = none. A command that changes nothing records no undo step (applies to all edit commands).
- Consequence: note lengths in notes.add/update are still unbounded (future limit).

## ADR-033: Clip editing semantics (T-020)
- Date: 2026-12-19 · PM approval: no (autonomous)
- Decision: `Clip` gains required `color` ("#RRGGBB", input case-insensitive, reported uppercase, alpha ignored; new clips keep Tracktion's track-derived colour) and `muted` (Tracktion clip mute). `clip.duplicate {clipId, start?, trackId?}` defaults to right after the source; overlaps are rejected (`clip_overlap`, ADR-026) rather than overwriting; copies get new note ids `n1..nk`. `clip.split {clipId, beat}` takes a song position; built by Vibe (not Tracktion `split()`, which keeps all notes and shifts the offset, breaking ADR-026); 1e-6-beat tolerance: notes starting at/after the split move (rebased, new ids), crossing notes are shortened in the first part, the first part keeps its ids; controller/sysex events stay in the first part. `clip.update {name?, color?, muted?}` validates first; no-op records no undo step. One shared `model::roundBeats` (`round(x*1e9)/1e9`, -0 → 0) for all reported beat values.
- Consequence: reported lengths after a split can carry ~1e-15 float noise (e.g. 0.3000000000000007) because lengths are stored unrounded; rounding note lengths in reports is a possible later cleanup.

## ADR-034: PM answers Q1, Q3, Q4, Q5, Q7 (2026-12-19)
- Date: 2026-12-19 · PM approval: yes (Bartek, project chat)
- Decision: Q1: the non-functional requirements in PRD §8 are confirmed as written. Q3: in the MVP, plugin-crash resilience = autosave + plugin scanning in a separate process; full out-of-process plugin hosting comes after the MVP. Q4: a human-facing analysis ("ears") panel in the UI only if it is cheap to implement, i.e. it reuses the M3 analysis commands and existing UI components; otherwise it is post-MVP. Q5: the provisional T-051 performance thresholds (release build: offline render >= 4x real time, 0 dropouts in 30 s with 16 tracks) stand. Q7 (T-012 manual check): the app works on Windows but the first window is larger than the monitor → new task T-093.
- Consequence: when M3 planning reaches UI work, add the analysis panel as a separate low-priority task and keep it only if it stays small.

## ADR-035: project.render parameters and semantics (T-089)
- Date: 2026-12-19 · PM approval: no (autonomous)
- Decision: the schema codegen (ADR-013) has no `oneOf`, so the backlog's `range: "song"|"loop"|{start, end}` is expressed as `range?: "song"|"loop"` plus top-level `start?`/`end?` in beats (given together, end > start, without `range`). `sampleRate` is an integer validated to 44100 or 48000 by the handler. Song = 0 to the latest clip end, no release tail (T-083 export should add a tail option); empty project + song → `invalid_params` (`params.range`); a range shorter than one sample → `invalid_params`. Loop uses the stored loop even when looping is off. Path must be absolute and end in `.wav`; existing directory → `invalid_params`; missing parent → `io_error` (no folder creation); existing files are replaced atomically (temp file + `ReplaceFileW`/rename). Output 32-bit float stereo; `peakDb` floored at -200. Render goes through `renderToWav(Project&)` (stops playback, ADR-030).
- Consequence: T-036, T-057 and T-083 use `{start, end}` as top-level params.

## ADR-036: Per-connection access levels (T-024)
- Date: 2026-12-19 · PM approval: no (autonomous; implements PRD §3)
- Decision: a client picks its access level in the WebSocket URL query: none/empty or `access=full` → full, `access=read` → read. Anything else (other params, repeats, other casing, empty value) is closed with 1008 before any message is handled, so a malformed request never ends up with full access; a connection whose level is not yet set counts as read. `CommandDispatcher::dispatch` refuses `mutates: true` commands on read connections before params/project checks with `permission_denied` (-32012, `data {code, method}`); refused notifications do not run or broadcast. Read connections still receive `project.changed`. In-process callers use full. MCP `--read-only` connects with `access=read` (replacing any `access=` in the URL) and lists only `mutates: false` tools. A Catch2 test pins the set of non-mutating commands ({notes.list, project.get, track.list, transport.get}); new queries (e.g. M3 analysis) must be added there.
- Consequence: future connection parameters need the strict query parser extended.

## ADR-037: Content-addressed audio store (T-021)
- Date: 2026-12-19 · PM approval: no (autonomous)
- Decision: `clip.importAudio {trackId, filePath, start}` copies the source into the project's store as `audio/<sha256 hex>.<wav|aiff|flac>` (copy first, hash the copy, rename; extension from the detected format; SHA-256 via `juce_cryptography`). Only JUCE's WAV/AIFF/FLAC readers. Import before the first save goes to a private staging store `<tmp>/vibe-unsaved-<uuid>/audio/`, deleted with the Project. `project.save` copies the whole store on the first save and on every save-as (closes the ADR-020 "save-as does not copy audio" consequence). Clips reference `audio/<hash>.<ext>` relative to the project folder. Stored files are never deleted (undo and clip.delete keep them). Clip length = file length at the tempo at import. `ClipKind` gains `audio`; `Clip.audioFile` is optional; `noteCount`/`notesHash` only on MIDI clips. Errors: missing file `not_found` (fs path), unsupported/corrupt/relative path/MIDI track `invalid_params`, fs failures `io_error`.
- Consequence: Tracktion plays audio clips 2 samples late with a ~6 ms resampler start-up glitch even at 1:1 (recorded in the golden) — investigate in T-022, together with clip.update for audio clips and refreshing live playback after save-as. Stale staging folders after a crash and import on the message thread (large files block RPC) are accepted for now.

## ADR-039: System audio output in the desktop app (T-091)
- Date: 2026-12-19 · PM approval: no (autonomous)
- Decision: new `AudioDeviceMode::system` (desktop app only) registers system device types and opens the platform's default output explicitly ("Windows Audio" = WASAPI shared, CoreAudio, ALSA) with no inputs, at the device's own rate/buffer; Tracktion's stored device settings never decide the device (the device is closed before switching type to avoid JUCE's 1.5 s sleep). On failure it falls back to the T-090 null device and logs the reason. Headless/tests never register system types. Build flags: `JUCE_WASAPI=1`, `JUCE_DIRECTSOUND=0`, `JUCE_ASIO=0` (no Steinberg ASIO SDK), `JUCE_ALSA=1`. `TransportState.audioOutput {name, type, sampleRate, bufferSize, isNull}` is required (no device → empty name/type, 0, isNull true). The mode is chosen once at startup; runtime device loss/selection is T-070. Desktop app `--smoke-test=audio-output` checks `transport.get` in-process.
- Consequence: T-091 AC3 (PM hears a synth clip after pressing Space) can only be checked once the transport bar UI (Space shortcut) and piano roll / track UI exist; until then an agent can create the clip over MCP.

## ADR-038: UI layout, theme tokens and view state (T-026)
- Date: 2026-12-19 · PM approval: no (autonomous)
- Decision: Ableton-like dark layout in plain React + CSS (no new dependency): transport bar top, browser left, arrangement centre, detail panel bottom, status bar. All colours/spacing/fonts are CSS custom properties in `ui/src/theme/tokens.css`. Splitters follow the WAI-ARIA window splitter pattern (pointer capture, arrows/Shift/Home/End, Enter collapses). Panel sizes and collapsed state are view-only state in localStorage (`vibe-daw.layout.v1`, validated and clamped), not project state, so they bypass the command layer. Limits: browser 160–480 px, detail 120–1200 px, arrangement keeps >= 400x160 px.
- Consequence: open minors (docs/reports/T-026.md): end drag on lostpointercapture, move focus after keyboard collapse, ruler fixed at 16 bars (timeline task).

## ADR-040: Proxy-free audio playback and audio clip properties (T-022)
- Date: 2026-12-19 · PM approval: no (autonomous)
- Decision: audio clips play the source file directly (`proxyAllowed = 0`, direct audio playback; FLAC is decoded into memory) instead of through Tracktion's resampling proxy, which made clips 2 samples late with a start-up glitch (ADR-037). Revisit when warp/reverse arrive. New commands `clip.setGain` (-70..+24 dB), `clip.setFades` (linear fades, beats, fadeIn + fadeOut ≤ length) and `clip.setOffset` (beats; shortens the clip so it never runs past the file end), all undoable, no-ops add no undo step. Units are beats at the clip-start tempo. `clip.split`/`clip.update` work on audio clips; `notes.*` on an audio clip returns `invalid_params`. The T-021 golden was re-recorded and is now sample-exact.
- Alternatives: keep proxies and compensate the latency (fragile, glitch remains).
- Consequence: fades are stored in seconds and the tempo-change and tiny-offset edge cases go to T-094; T-034 must keep `dirty: false` after opening legacy projects.

## ADR-041: Arrangement view rendering and zoom (T-027)
- Date: 2026-12-19 · PM approval: no (autonomous)
- Decision: the arrangement is plain DOM (absolutely positioned divs, no canvas or new dependency). Horizontal zoom is UI view state in px/beat, clamped to 1–256, Ctrl+wheel zooms around the mouse position; scroll is native. Bar/beat math lives in pure helpers from the project's time signature; the ruler only renders marks in the visible range and is one `role="img"` with an `aria-label`. Clip note previews come from `notes.list`, cached per clip and refreshed when the project snapshot hash changes; one immediate retry on failure. Elements expose `data-*` attributes (clip id, start, length) for Playwright.
- Alternatives: canvas rendering (faster for huge projects, harder to test and make accessible); revisit if DOM performance becomes a problem.
- Consequence: T-029/T-030/T-032 build on these helpers and view state.

## ADR-042: Engine shutdown stops Tracktion's job pool explicitly (Windows CI)
- Date: 2026-12-19 · PM approval: no (autonomous)
- Decision: `~EngineHost` calls `stopBackgroundJobThreads()` before destroying `tracktion::Engine`: stops running jobs, then makes each BackgroundJobManager pool thread exit and waits up to 30 s, instead of JUCE ThreadPool's 500 ms stop timeout which asserted on loaded Windows runners. Reproduced on Linux by starving the pool threads; Windows confirmation pending on CI.
- Consequence: bare `tracktion::Engine` in the T-002 test and the 2 s "thumb cache"/"Preview Buffer" threads can still hit the assertion under extreme stalls; parallel realtime tests may cause the stalls (not investigated).

## ADR-043: Waveform peaks query and peak cache (T-023)
- Date: 2026-12-19 · PM approval: no (autonomous)
- Decision: `clip.getPeaks {clipId, pointsPerBeat}` returns `{points, channels: [{min[], max[]}]}`; bucket i covers clip beats [i/ppb, (i+1)/ppb), points = ceil(length × ppb), beats map to file samples through the clip offset and the clip-start tempo (ADR-040), past the file end is silence. Clip gain is applied (unclamped); fades and mute are not (the UI draws fades). Limits: ppb in (0, 1024], ≤ 65536 points, else `invalid_params`. An in-memory engine-owned cache keeps min/max per 64-sample block per file, keyed by path + size + mtime, LRU above 64 MiB (newest always kept); no files written, so `mutates: false` (ADR-021). First read runs on the message thread, as import does (ADR-037).
- Consequence (review minors, accepted for M1): buckets shorter than 64 samples can include neighbouring samples; very long files exceed the budget and block RPC on first read; tests only use 120 BPM / 48 kHz; many-channel files give large replies.

## ADR-044: Track header interactions (T-029)
- Date: 2026-12-19 · PM approval: no (autonomous)
- Decision: track selection is UI view state (like zoom). Adding a track (header/empty-area context menu, Ctrl+T audio, Ctrl+Shift+T MIDI, Cmd on macOS) inserts below the selection via `track.create {index}` and selects it, as in Ableton. Rename: double-click, F2 or Enter; trimmed, blank/unchanged sends nothing, max 64 chars. Delete/Backspace only when a header has focus (no global Delete, to leave room for clip deletion). Reorder: pointer-event drag with capture (same in WebView2 and WKWebView) plus Alt+Up/Down. Ctrl+T/Ctrl+Shift+T are taken by desktop Chrome in plain-browser dev mode; they work in the app WebView and Playwright.
- Consequence (review minors, follow-up when touching this code): stale focus request on remount, shortcut not blocked in TEXTAREA/SELECT and on key repeat, drag index not refreshed if tracks change mid-drag, menu focus when all items are disabled, rename state survives disconnect, name limit not from the schema.

## ADR-045: Transport bar, loop strip and playhead (T-032)
- Date: 2026-12-19 · PM approval: no (autonomous)
- Decision: no transport push notification yet (ADR-030), so a small external store polls `transport.get` at 30 Hz while playing, 500 ms while stopped, and at once after `project.changed` or a UI transport command; the playhead re-renders on its own, not the arrangement. Space toggles play/stop from the latest engine state; all global shortcuts (Space, Ctrl+T, Ctrl+Shift+T, +/-) share one `isEditableTarget` check and ignore text inputs. Tempo (20–999) and time signature (n/d, d ∈ {1,2,4,8,16,32}) fields commit on Enter/blur only when the user typed; otherwise they show the live engine value, so an agent's change is never reverted. A 12 px loop strip above the ruler: drag draws a new loop range, grips resize, one `transport.setLoop` per gesture (one undo step); ruler click sets the position; both snap to the finest visible grid line. Position display counts beats in the denominator's note value.
- Consequence: moving the loop by dragging, Space in menus and a loop-toggle race go to T-095. A transport notification would replace polling later.

## ADR-046: Piano roll view (T-030)
- Date: 2026-12-19 · PM approval: no (autonomous)
- Decision: double-clicking a MIDI clip opens it in the detail panel (plain DOM, reuses ADR-041 timeline helpers). Note names follow the schema: MIDI 60 = C4, sharps only. Open clip, horizontal zoom (1–256 px/beat) and row height (6–32 px) are UI view state; Ctrl+wheel zooms horizontally, Alt+wheel vertically, plus buttons. On open the clip's bars fill the width and the view centres on the notes' pitch range (highest note near the top if the range is taller). The ruler shows song bars.beats; outside the clip is shaded. Notes come from its own `notes.list` keyed on the clip's `notesHash`; a failure shows an error bar with Retry. Velocity shading via `color-mix()` with a single-colour fallback. The piano roll closes on `project.new`/`project.open`.
- Consequence: keyboard access (focusable clips, Enter to open, labelled notes) is a follow-up for T-031.

## ADR-047: edit.batch, clip.setStart and arrangement clip gestures (T-028)
- Date: 2026-12-19 · PM approval: no (autonomous; extends the command layer within ARCHITECTURE.md)
- Decision: new command `edit.batch {label?, commands: [{method, params?}]}` (MCP `batch_edit`) runs up to 256 undoable commands in ONE undo transaction, all-or-nothing: entries are validated before anything runs (unknown → `unknown_command`; non-undoable, nested batch, undo/redo, project.*, transport.play/stop/setPosition → `invalid_params`; >256 → `limit_exceeded`), each entry sees the previous entries' effects, a failing entry rolls back everything (redo history untouched) and its error keeps its code with `data.index`, `data.method` and `data.path` prefixed `params.commands[i].`. One `project.changed` per batch; a no-op batch adds no undo step; the label names the undo step. The schema codegen (ADR-013) gains free-form object properties (`{"type":"object","additionalProperties":true}` without properties → `nlohmann::json` / TS `object`). New command `clip.setStart {clipId, start}` moves only the left edge, keeping content at its song position: MIDI notes (hidden ones too) are rebased; notes starting before the new start are removed (as `clip.split`, ids returned in `removedNoteIds`); audio offset follows and cannot go before the file start; fades as `clip.resize`. MIDI clip offset stays 0 everywhere. UI: clip selection is view state; multi-clip delete/duplicate/split/move each send one `edit.batch`; right edge = `clip.resize`, left edge = `clip.setStart`; adaptive edit grid (halved while ≥ 8 px, down to 1/16), Alt disables snapping; Ctrl+E splits at the last clicked position; clip shortcuts ignore keys from inside the piano roll and defer to a focused track header.
- Consequence: review minors open: `setMidiClipStart` ignores a non-zero MIDI offset (none exists today); setStart no-op check uses exact equality.

## ADR-048: Stopped position comes from the frozen play head (T-016 follow-up)
- Date: 2026-12-19 · PM approval: no (autonomous)
- Decision: `PlaybackController::stop()` stops Tracktion's transport first, then reads the play head that `PlayHead::stop()` froze, then sets the transport to that position. Reading before stopping let the play head freeze one audio block later than the stored position, and Tracktion's TransportControl timer copied it ~200 ms later, so `transport.get` drifted by a block after stop (seen on Windows CI and once on Linux). A stop may land up to one block after the request.
- Consequence: residual risk if the audio thread stalls > 200 ms right after a stop; `transport.setPosition` while stopped without a device may share the lag-copy pattern (not observed).

## ADR-049: Piano roll editing (T-031)
- Date: 2026-12-19 · PM approval: no (autonomous)
- Decision: every gesture sends exactly one `notes.*` command (they take arrays), so it is one undo step: draw (B or toolbar; click adds a grid-length note, velocity 100), click/Shift/Ctrl select, box select, Ctrl+A, drag move (time + pitch, snapped to the finest visible grid, clamped to the clip and 0..127), right-edge resize, Delete, arrows (grid step / semitone, Shift = octave), Quantize button and Ctrl+U (selection or all, strength 1). Velocity lane maps its measured height to 1..127. Sent edits stay in a pending list re-applied on top of `notes.list` replies until a reply requested after the command resolved arrives (relies on the engine sending a response before its `project.changed` broadcast); drags are stored as relative changes by note id and applied to the latest notes at release, so concurrent agent edits survive. Note shortcuts live on the focused note editor and always consume Delete/Backspace/Ctrl+D/E so arrangement clip shortcuts never act behind it. Clips are focusable; Enter on a MIDI clip opens it and focuses the editor; notes are listbox options with descriptive labels.
- Consequence: no aria-activedescendant / per-note keyboard focus yet; clip tab stops grow with arrangement size (roving tabindex later).

## ADR-050: Audio clips in the UI (T-033)
- Date: 2026-12-19 · PM approval: no (autonomous)
- Decision: waveforms are SVG envelope paths (one per channel) from `clip.getPeaks`, stretched over the clip; points per beat = next power of two ≥ zoom px/beat (≤ 1024, halved to fit 65536 points); per-clip cache of up to 4 resolutions keyed on file/offset/length/gain/tempo, 80 ms debounce, one retry, old peaks kept until new arrive; moves never refetch, gain changes do. "Import audio…" sits in the audio track header context menu and places the clip after the track's last clip. A file-picker abstraction (`ui/src/files/filePicker.ts`) has a browser path-input dialog now; T-035 plugs the native dialog in. Fade-in/out and gain handles show on a selected audio clip ≥ 48 px wide, clear of the T-028 resize zones; one `clip.setFades`/`clip.setGain` per gesture; gain drag 0.5 dB/px (Shift 0.1), double-click resets to 0 dB; fades do not snap.
- Consequence (review minors, follow-up): peaks fetched for all clips, not only visible ones; no back-off/offline marker for failing peaks; dialog focus trap; handles not keyboard-accessible; schema limits duplicated in UI.

## ADR-051: Fades stay in beats across tempo changes (T-094)
- Date: 2026-12-20 · PM approval: no (autonomous)
- Decision: Tracktion keeps fades in seconds; on every tempo-map change (`changeTempoMapKeepingBeats`) the engine records each audio clip's fade lengths in beats before the change and rewrites the seconds afterwards, inside the same undo transaction (clips whose tempo did not change are skipped). The project file format is unchanged. Fades that no longer fit are scaled by Tracktion as after `clip.resize` and come back intact. `model::minClipLengthBeats` (1e-6, equal to the overlap tolerance) is the one minimum clip length used by `clip.split` and `clip.setOffset`.
- Consequence: exact only with a single tempo (true in M1); a tempo map with changes inside clips needs another look. A real minimum clip length (e.g. one sample) would be raised in this one constant; `clip.setStart` should switch to it too.

## ADR-052: UI-to-MCP parity check (T-025)
- Date: 2026-12-20 · PM approval: no (autonomous)
- Decision: `ui/scripts/mcpParity.ts` uses the TypeScript compiler API to collect every command the UI sends (`EngineClient.call`, `batchEntry`, `BatchCommand` literals, generic wrappers narrowed to literal unions) and fails, naming file:line and command, when one is unknown or `mcp: false` in `schema/commands/*.json`, when a method is not statically known, when the client method escapes, or when a raw WebSocket is created/sent outside `ui/src/engine/rpcClient.ts` (also an ESLint rule). Runs in `pnpm test` (Vitest, new MIT dev dependency vitest 5.1.2 in ui) and in Linux CI. Uses Node type stripping, so Node ≥ 22.6.
- Consequence: limits documented in ui/README.md (untyped batch objects, `as` casts, `BatchCommand | undefined`); root `pnpm test` runs only UI unit tests.

## ADR-053: Interaction polish decisions (T-095)
- Date: 2026-12-20 · PM approval: no (autonomous)
- Decision: Alt+drag on the loop brace body moves the loop (length kept, start moved by whole grid steps, ≥ 0, one `transport.setLoop`); in the loop strip Alt means "move", unlike clip gestures where Alt disables snapping (ADR-047). The global Space shortcut ignores targets inside `[role=menu]` (WAI-ARIA: the focused item activates) and, from T-034, menu triggers with `aria-haspopup`. The Loop toggle uses whichever loop state arrived last (project snapshot or transport poll). Header focus requests are cleared once applied; Ctrl+T/Ctrl+Shift+T ignore key repeat; track drag recomputes against current rows and cancels if the track vanished; a context menu with all items disabled focuses itself; rename ends when editing becomes impossible. These close the open follow-ups listed in ADR-044 and ADR-045.
- Consequence: review minors: brace-body detection via test id, no drag threshold for loop gestures, Alt alone may trigger Windows menu mode in the app (check on Windows).

## ADR-054: Test VST3 plugins (T-038)
- Date: 2026-12-20 · PM approval: no (autonomous)
- Decision: three JUCE VST3 test plugins in tests/plugins (target `vibe-test-plugins`): VibeTestSynth (pure sine per note, gain × velocity/127, `gain` param, programs "Default" 0.5 and "Quiet" 0.125), VibeTestGain (`gainDb` -60..+12 dB linear range, APVTS state), VibeTestCrash (null write in createPluginFilter). Crash builds into its own folder (`test-plugins-crash`) with `VST3_AUTO_MANIFEST FALSE` so neither the build nor a scan of `test-plugins` ever loads it; its crash is tested only in a child process (`juce_vst3_helper`, SetErrorMode on Windows). Tests get the paths via `VIBE_TEST_PLUGINS_DIR` / `VIBE_TEST_CRASH_PLUGINS_DIR`. JUCE's bundled VST3 SDK is dual-licensed (GPLv3 option), so compatible.
- Consequence: each plugin compiles its own JUCE copy (CI time); review minor: link only juce_audio_processors to save build time.

## ADR-055: Dirty flag, edit history and file operations in the UI (T-034)
- Date: 2026-12-20 · PM approval: no (autonomous)
- Decision: `project.get` has a required `dirty`. A `SavePoint` gives each recorded undo step an id; saving marks the current step; undo/redo back to it makes the project clean (Ableton-like); undoing past it and making a new change loses it until the next save. Failing, no-op, empty-batch and transport commands never change it; new/opened projects (incl. the legacy proxyAllowed fix-up) are clean. JUCE 8's UndoManager resurrects stashed redo steps when a failed command is rolled back (its stash cannot be emptied via the public API), so `SavePoint` is the authority for redo: `edit.redo`/`edit.getHistory` only offer redo steps both agree on. New query `edit.getHistory {canUndo, canRedo, undoDescription?, redoDescription?}` (MCP `get_history_edit`). UI: DOM menu bar (File: New/Open/Save/Save As; Edit: Undo/Redo with step names) as a `nav` landmark with popup buttons; Ctrl/Cmd+Z, Ctrl+Shift+Z, Ctrl+Y, Ctrl+N/O/S, Ctrl+Shift+S, skipped in text fields; New/Open on a dirty project ask Save/Don't save/Cancel in an in-app dialog after a fresh `project.get`; modal dialogs trap focus and block keys behind them; title "• Name — Vibe DAW" sent to the desktop window via a `vibeShell` `title` event (≤ 256 chars). The file-picker abstraction from T-033 gains project open/save pickers for T-035.
- Consequence: theoretical: a step JUCE records outside a command could be undone but not redone.

## ADR-056: Real-AI scenario harness (T-037)
- Date: 2026-12-20 · PM approval: partly (decision card on how to run AC1; recommended option "both" assumed until answered)
- Decision: Real-AI scenarios live in `tests/ai/` (`m1-loop.md` prompt, `check.mjs` checker on a saved `project.get` state, `run-scenario.sh`/`.ps1` that drive `claude -p` with the MCP server, a temp cwd, `--setting-sources user` and no built-in tools). Because the agent container cannot sign in to `claude`, scenarios can also run through a bridge (`prompt.mjs --bridge` + `mcp-call.mjs`): a Claude agent in the session gets the prompt and calls MCP tools only through the bridge, then the same checker judges the result. The checker logic is unit-tested with fixtures (pass and every failure mode). The PM may additionally run `tests/ai/run-scenario.sh m1-loop` locally with a signed-in Claude Code.
- Consequence: AC1 evidence for T-037 comes from a Claude agent via the bridge, not from `claude -p`. Open minors: `run-scenario.sh` always rebuilds the MCP dist (possible race with the vitest harness test); the ps1 setup steps are not all under its cleanup handler.

## ADR-057: Mixer channel model (T-047)
- Date: 2026-12-20 · PM approval: no (autonomous)
- Decision: Each track's volume and pan live in Vibe's own `TrackFaderPlugin`, always the last plugin on the track (inserted lazily for projects saved before T-047). Volume in dB from -100 (= -inf, silence) to +6. Pan law: θ = (pan + 1)·π/4, L = √2·cos θ, R = √2·sin θ, so a centred mono source keeps its level and a hard-panned one is silent on the other side; a hard-panned stereo source gains +3.01 dB on the kept side (accepted, like many DAWs). Mute and solo are track properties changed through the UndoManager; all four commands are undoable and appear per track in `project.get`.
- Consequence: Renders were 3 dB low because Tracktion's default master volume is -3 dB, not because of the pan law; T-049 (master channel) now sets new projects to 0 dB and fixes the misleading comments. Non-ASCII text in Linux shell events moved to T-096.

## ADR-058: Native file bridge `window.vibeNative` (T-035)
- Date: 2026-12-20 · PM approval: no (autonomous)
- Decision: The desktop app injects a small bridge script (`app/bridge/vibeNativeBridge.js`, embedded at build time, ASCII-only, < 16 KB for MSVC string literals) that defines a frozen `window.vibeNative` with `ping`, `chooseAudioFile`, `chooseProjectToOpen`, `chooseProjectSaveLocation` and `onFilesDropped`, using JUCE 8's native-function invoke/complete protocol (call ids from 1e9 to avoid collisions). The UI only reads `window.vibeNative` (easy to mock); without it, the browser path prompts are used. Native dialogs are JUCE async FileChoosers, one at a time (a second request returns cancelled); Save As adds `.vibe`. OS file drops arrive via a JUCE drop target on the window content, and the WebView's own `file://` navigation on drop is refused and forwarded as a drop without position (the UI then uses the last dragover position, if < 5 s old). Dropped audio files are imported via `clip.importAudio` after the track's last clip, in order; non-audio files are skipped with a message. `--smoke-test=bridge` pings the bridge in Windows CI.
- Consequence: On WebView2/WKWebView the navigation fallback may deliver only the first file of a multi-file drop (checked by the PM, Q10). Non-ASCII shell-event text on Linux is T-096.

## ADR-059: Level metering (T-050)
- Date: 2026-12-20 · PM approval: no (autonomous)
- Decision: Own lock-free `LevelMeter` (stereo peak/RMS in relaxed atomics; peak hold falling 24 dB/s, RMS time constant 150 ms, < -150 dBFS snaps to silence, silence after 250 ms without audio). Track meters are post-fader in `TrackFaderPlugin` (muted tracks read silence; offline renders are not metered). The master meter is a `LevelMeterNode` installed through Tracktion's static `EditNodeBuilder::insertOptionalLastStageNode` hook (private header; one engine per process; re-check on Tracktion upgrades). Tracktion's `LevelMeasurer` is not used because it locks on the audio thread. Query `mixer.getMeters` and notification `mixer.meters` share `MixerMeters {tracks: TrackMeter[], master: Meter}`; -160 dBFS stands for -inf (JSON has no infinity). Returns (T-048) will appear in `tracks`. `RpcServer` broadcasts every 50 ms while playing, to all clients incl. read-only, skipped while a command runs, nothing after stop.
- Consequence: Review minors accepted: a rare one-read drop to silence from unsigned time wrap, the static hook not restored when several EngineHosts exist (tests only), the 20 Hz timer runs while stopped (cheap early return).

## ADR-060: Plugin scanning in child processes (T-039)
- Date: 2026-12-20 · PM approval: no (autonomous; out-of-process scanning was agreed in Q3/ADR-034)
- Decision: `plugins.scan` starts one child process per plugin file: the engine's own executable in `--plugin-scan-worker VST3 <file> <out.xml> [watchdogMs]` mode (`vibe-engine` or the desktop app), result written via temp file + rename with a `complete="1"` marker; a missing/incomplete result = crashed. Tracktion's `PluginScanMasterProcess` is not used (needs a JUCEApplication loop in the child). Children cannot outlive or hold the engine: POSIX parents mark fds close-on-exec, the vibe-engine worker closes fds >= 3, Linux uses `PR_SET_PDEATHSIG`, Windows uses `CreateProcessW` without handle inheritance in a kill-on-close job object, and every worker has a watchdog `_Exit`. The scan stays synchronous on the message thread but is bounded: 15 s per file and a 40 s budget per call (under the MCP 55 s request timeout); unscanned files are returned in `remaining` with `complete: false`, and a later call with `paths = remaining` continues. The catalogue is Tracktion's known-plugin list (settings key `knownPluginList64`), flushed after each scan; explicit scan paths are remembered (`vibePluginSearchPaths`); a rescan replaces entries under the scanned roots, and a default scan drops entries under remembered folders that no longer exist. Filesystem roots are refused. VST3 ids are `vst3:` + 8 hex digits of the JUCE uniqueId; built-ins come from Vibe's device table. Windows argv is rebuilt from `CommandLineToArgvW` (non-ASCII paths). `vibe-engine --settings-dir` added.
- Alternatives: asynchronous scan with progress notifications (better UX for big plugin folders); revisit when the plugin browser UI needs it.
- Consequence: review minors open: an fd opened by another thread between marking and exec can leak into the macOS app worker (bounded by the watchdog); the folder walk is not counted in the 40 s budget; Windows timeout/kill paths have no unit tests; the explicit settings flush is not covered by a test.

## ADR-061: Loudness and level statistics (T-060)
- Date: 2026-12-20 · PM approval: no (autonomous)
- Decision: Own implementation in `vibe::analysis::measureLevels` (no new dependency). K-weighting derived for any sample rate by the bilinear transform from the analog prototype behind the BS.1770-4 48 kHz coefficients (exact at 48 kHz). Integrated loudness per BS.1770-4 (400 ms blocks, 100 ms hop, -70 LUFS absolute and -10 LU relative gates); momentary 400 ms and short-term 3 s, ungated; LRA per EBU Tech 3342 (3 s windows, -20 LU relative gate, 10th–95th percentile, nearest rank). True peak with an own polyphase Kaiser-windowed sinc (24 taps/phase instead of Annex 2's 12, ≤ 0.01 dB error up to 0.4 fs), oversampling `max(4, ceil(176400/fs))` ≤ 16, signal assumed silent outside the buffer. All channel weights 1.0 (no surround weights). -160 stands for -inf (as ADR-059); never NaN. Clipped = |x| ≥ 1.0 or non-finite. Correlation = Pearson without mean removal over channels 0/1 (mono 1, silent 0). Crest factor = overall sample peak − overall RMS.
- Consequence: Because the outside of the buffer counts as silence, a range that starts or ends mid-signal can show true-peak overshoot that the material doesn't contain; T-063 must render context around a range or ignore edge positions (noted in T-063). Open minors: no test isolates the -70 LUFS absolute gate; one full-channel scratch copy (~115 MB for 10 min at 48 kHz).

## ADR-062: ASCII-JSON wire format on the WebView bridge (T-096, amends ADR-058)
- Date: 2026-12-20 · PM approval: no (autonomous)
- Decision: JUCE's Linux WebKitGTK helper rebuilds `juce::String` from raw UTF-8 bytes and asserts on non-ASCII. So, on every platform, all payloads we send through the JUCE WebView bridge are JSON *strings* whose text is pure ASCII (non-ASCII as `\uXXXX`, astral characters as surrogate pairs, lone surrogates → U+FFFD on the page side): `vibeShell` events, each `window.vibeNative` argument, native-function results (a cancelled dialog is `"null"`) and `vibeNativeDrop` events. The `window.vibeNative` API itself is unchanged. The encoder exists in `ui/src/shell/asciiJson.ts`, the injected bridge script and the inline smoke script, tied together by a shared golden string; the C++ side is `app/core/WebViewJson.cpp`. CMake rejects a non-ASCII bridge script. `--smoke-test` (all kinds) now also waits for the first window title after `projectLoaded` and the app logs every title.
- Consequence: Review minors: the smoke test accepts any non-empty title (not specifically one with U+2014); a title arriving before `projectLoaded` would make the smoke test time out (cannot happen in the current flow).

## ADR-063: Device chain model and plugin state persistence (T-040)
- Date: 2026-12-20 · PM approval: no (autonomous)
- Decision: Device commands `device.addInstrument` (any instrument from `plugins.list`, built-in or VST3; `kind` optional check), `device.addEffect`, `device.remove`, `device.move`, `device.setBypass`; all undoable; devices in `project.get` carry `id, pluginId (catalogue id), name, bypassed`. Device indexes count only reported devices (not the internal fader or foreign plugins); the fader stays last and the instrument stays first (`invalid_params` otherwise); moves only within a track. Bypass = Tracktion `Plugin::setEnabled(false)` (a bypassed instrument is silent). New error `device_not_found` (-32013). Plugin state persistence rule (governs T-041/T-042/T-044): plugin state that changes outside commands (state chunks, descriptions Tracktion rewrites when preparing a plugin, later parameter changes from plugin UIs) is persisted at save time without undo actions — `project.save` flushes the Edit in a temporary transaction, serialises the XML and undoes that transaction (`flushedEditXml`), and marks the project saved only if no undo actions remain. Bus layouts are always written outside undo (`storeBusLayoutOutsideUndo`) so undo never re-applies a layout to a running plugin. Code that needs current plugin state in the tree writes it outside undo (`storePluginStateOutsideUndo`), as `device.remove` does so that undoing a removal restores the state at removal. `PluginOrderWatcher` restarts playback when plugin order changes (Tracktion ignores child-order changes).
- Consequence: The live tree may hold older plugin state than the saved file. Open items for T-041: store plugin state before any other removal (e.g. `track.delete`); recheck that VST3 state is fully described by the chunk + program number once parameters/automation exist; the temporary save transaction counts toward the undo limit (30 levels) and could push out the oldest step; JUCE VST3 wrapper assertions about bus arrangements on first play with the test plugins. The VST3 goldens include Tracktion's -3 dB master and must be re-recorded in T-049.

## ADR-064: Track mixer controls in the track headers (T-055)
- Date: 2026-12-20 · PM approval: no (autonomous)
- Decision: The 44 px track header gets a second row: M (lit yellow while muted, unlike Ableton's activator) and S (blue, plain toggle, no exclusive solo) buttons, a volume slider (curve dB = 60·log10(p) + 6, bottom = -inf/-100 dB, 0 dB at ~79 %, relative horizontal drag, Shift finer, double-click 0 dB, rounded to 0.01 dB), a pan knob (vertical drag, double-click centre, shown 50L/C/50R) and a stereo peak meter (linear -60..+6 dB, fed by `mixer.meters`, 24 dB/s fall and 250 ms stale timeout as the engine, DOM updated via requestAnimationFrame without React re-renders, meter store indexed by track id). Each gesture sends one command on release (one undo step); each keydown incl. auto-repeat is one step. Controls are `role="slider"` with `aria-valuetext`; Delete/Backspace on them resets and is consumed. Pending values: a sent value is shown until a snapshot received after the command's answer is rendered, ordered by a `SnapshotClock` counting received `project.changed` (relies on answer-before-broadcast, ADR-049); keys/double-click/toggles act on the shown value. Tests that delay engine messages use Playwright `page.routeWebSocket`.
- Consequence: Review minor open: two assertions in the late-snapshot test don't prove the pending value clears after release.
