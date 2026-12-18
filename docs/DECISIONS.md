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
