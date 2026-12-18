# Backlog

Machine-readable. Edit statuses only with `python3 scripts/backlog.py set <ID> <status>`;
validate with `python3 scripts/backlog.py validate`. Format rules:

- Task heading: `### T-NNN: <title>` (IDs never reused).
- Fields, in this order: `Status`, `Depends` (`none` or comma-separated IDs), `Attempts` (`n/3`), `Milestone`, `Description`, `Acceptance`.
- Status ∈ `todo`, `in_progress`, `done`, `blocked`, `needs_decision`.
- Acceptance items: `  - [ ] ACn: <measurable criterion> (<how verified>)`. Ticked `[x]` only after the tester's report says PASS.
- `done` requires `docs/reports/T-NNN.md` with `Verdict: PASS` (enforced).

Milestones: **M0** foundation · **M1** arrangement · **M2** sound (VST3, built-ins, mixer) · **M3** ears · **M4** recording, automation, versioning, export.

---

## M0 — Foundation

### T-001: CMake skeleton with JUCE and Tracktion Engine
- Status: done
- Depends: none
- Attempts: 0/3
- Milestone: M0
- Description: Top-level CMake project with presets, CPM-managed JUCE 8 and Tracktion Engine, a `vibe-engine` console executable, `.clang-format`, and `scripts/setup.sh` installing Linux build dependencies.
- Acceptance:
  - [x] AC1: `cmake --preset linux-debug && cmake --build --preset linux-debug` exits 0 on a clean clone after `scripts/setup.sh` (command output)
  - [x] AC2: `vibe-engine --version` prints a semantic version and exits 0 (command output)
  - [x] AC3: JUCE and Tracktion Engine versions are pinned to exact tags/commits in CMake (file inspection)

### T-002: Unit test harness
- Status: done
- Depends: T-001
- Attempts: 0/3
- Milestone: M0
- Description: Catch2 v3 via CPM, `tests/` target registered with CTest, one sample test touching the engine library.
- Acceptance:
  - [x] AC1: `ctest --preset linux-debug` runs ≥1 test and exits 0 (command output)
  - [x] AC2: A deliberately failing test makes `ctest` exit non-zero (verified by tester, then reverted)

### T-003: CI on Linux, Windows and macOS
- Status: done
- Depends: T-002
- Attempts: 0/3
- Milestone: M0
- Description: GitHub Actions workflow building and running CTest: ubuntu + windows on pushes to `develop` and PRs, macos on PRs to `main` and manual dispatch (ADR-014); keeps the existing docs/backlog validation job.
- Acceptance:
  - [x] AC1: Workflow file passes `actionlint` (command output)
  - [x] AC2: A push to `develop` produces green Linux and Windows runs; a manual `workflow_dispatch` run is green on all three OSes, and macOS also runs on PRs to `main` (GitHub Actions run URLs in report; PM decision Q2, ADR-014)

### T-004: Command schema and code generation
- Status: done
- Depends: T-001
- Attempts: 0/3
- Milestone: M0
- Description: `schema/` holds JSON Schema definitions of commands (params, result, undoable flag). A generator produces C++ structs/(de)serializers and TypeScript types. Generation runs as part of the build.
- Acceptance:
  - [x] AC1: Adding a command to `schema/` regenerates C++ and TS types on build without manual steps (tester adds a dummy command, builds, removes it)
  - [x] AC2: Generated TS passes `tsc --noEmit` in strict mode (command output)
  - [x] AC3: Round-trip unit test: C++ params serialize to JSON and back equal (Catch2)

### T-005: Command layer core with undo/redo
- Status: done
- Depends: T-002, T-004
- Attempts: 0/3
- Milestone: M0
- Description: Command registry and dispatcher over a wrapped `tracktion::Edit`; undo/redo; commands `project.new`, `project.get`, `edit.undo`, `edit.redo`. Errors returned as structured results, never thrown to callers.
- Acceptance:
  - [x] AC1: Dispatching an unknown command returns an error result with code `unknown_command` (Catch2)
  - [x] AC2: `project.new` followed by `project.get` returns an empty project with tempo 120 and 4/4 (Catch2)
  - [x] AC3: Any undoable command followed by `edit.undo` restores `project.get` output byte-for-byte (Catch2)

### T-006: Headless engine and offline render
- Status: done
- Depends: T-002
- Attempts: 0/3
- Milestone: M0
- Description: `vibe-engine --headless` starts with no window and a null audio device; library function renders an Edit range to a WAV file offline.
- Acceptance:
  - [x] AC1: `vibe-engine --headless` starts and stays alive on a machine with no audio device (CI Linux log)
  - [x] AC2: Offline render of an empty 4-bar edit at 120 BPM produces a WAV of 8.000 s ± 1 sample, all samples zero (Catch2)

### T-007: WebSocket JSON-RPC server
- Status: done
- Depends: T-005, T-006
- Attempts: 0/3
- Milestone: M0
- Description: Engine exposes the command layer as JSON-RPC 2.0 over WebSocket on 127.0.0.1 (configurable port); publishes `project.changed` notifications.
- Acceptance:
  - [x] AC1: A script client sends `project.get` and receives a valid JSON-RPC result (integration test)
  - [x] AC2: Server refuses connections from non-loopback addresses (integration test)
  - [x] AC3: A mutating command triggers a `project.changed` notification to all connected clients (integration test)

### T-008: Project save and open
- Status: done
- Depends: T-005
- Attempts: 0/3
- Milestone: M0
- Description: Commands `project.save` and `project.open` using a project folder (`<name>.vibe/`) containing the Edit and an audio folder.
- Acceptance:
  - [x] AC1: Save then open yields identical `project.get` output (Catch2)
  - [x] AC2: Opening a missing or corrupt project returns a structured error, engine keeps running (Catch2)

### T-009: Track commands
- Status: done
- Depends: T-005
- Attempts: 0/3
- Milestone: M0
- Description: `track.create` (midi|audio), `track.delete`, `track.rename`, `track.list`, `track.move`. All undoable.
- Acceptance:
  - [x] AC1: Each command changes `project.get` as specified in its schema (Catch2, one test per command)
  - [x] AC2: Each command is undoable (Catch2)

### T-010: MCP server skeleton
- Status: in_progress
- Depends: T-007, T-009
- Attempts: 0/3
- Milestone: M0
- Description: pnpm workspace; `mcp-server/` with the official MCP SDK over stdio; tools generated from `schema/`; first tools `get_project`, `create_track`, `list_tracks`.
- Acceptance:
  - [ ] AC1: Vitest integration test starts headless engine + MCP server, calls `create_track` via an MCP client, then `list_tracks` returns the new track
  - [ ] AC2: MCP `tools/list` contains exactly the tools defined in `schema/` marked `mcp: true` (Vitest)
  - [ ] AC3: `claude mcp add` instructions in `mcp-server/README.md` work in a fresh Claude Code session (tester runs it, transcript excerpt in report)

### T-011: UI skeleton in the browser
- Status: in_progress
- Depends: T-007, T-009
- Attempts: 0/3
- Milestone: M0
- Description: `ui/` Vite + React + TS app connecting to the engine over WebSocket, showing the track list and an "Add track" button. Playwright test setup that starts a headless engine.
- Acceptance:
  - [ ] AC1: Playwright test: clicking "Add MIDI track" results in a new track in `track.list` from the engine
  - [ ] AC2: A track created via RPC (as the agent would) appears in the UI within 500 ms (Playwright)
  - [ ] AC3: Screenshot of the page attached to the report

### T-012: Desktop shell with WebView
- Status: todo
- Depends: T-011, T-003
- Attempts: 0/3
- Milestone: M0
- Description: `app/` JUCE application: window with a WebView (WebView2 on Windows, WKWebView on macOS) loading the built `ui/`, engine running in-process.
- Acceptance:
  - [ ] AC1: CI builds the app on Windows and macOS (Actions run URL)
  - [ ] AC2: Windows CI job launches the app with `--smoke-test`, which loads the UI, receives `project.get` over the bridge and exits 0
  - [ ] AC3: Manual check on Windows by PM listed under "Questions for PM" (not blocking `done`)

### T-013: Golden render comparison utility
- Status: done
- Depends: T-006
- Attempts: 0/3
- Milestone: M0
- Description: Test helper comparing a rendered WAV with a stored golden file (per-sample tolerance and RMS-difference threshold), with a flag to (re)record goldens.
- Acceptance:
  - [x] AC1: Identical files compare equal; a file with a +1 dB change fails (Catch2)
  - [x] AC2: Re-recording requires an explicit `VIBE_UPDATE_GOLDENS=1` (Catch2 / docs)

### T-014: Plan backlog for M1–M4
- Status: in_progress
- Depends: T-005
- Attempts: 0/3
- Milestone: M0
- Description: Decompose PRD §4 into atomic tasks (≤ 1 day of agent work each) for M1–M4, with dependencies and measurable acceptance criteria; record decomposition assumptions in DECISIONS.md.
- Acceptance:
  - [ ] AC1: Every PRD §4 item maps to ≥1 task (mapping table in report)
  - [ ] AC2: `python3 scripts/backlog.py validate` exits 0 (no cycles, no unknown dependencies)
  - [ ] AC3: Every new acceptance criterion names how it is verified (reviewer check)

## M1 — Arrangement (seed tasks; T-014 adds the rest)

### T-015: MIDI clips and notes
- Status: todo
- Depends: T-009
- Attempts: 0/3
- Milestone: M1
- Description: Commands `clip.createMidi`, `clip.delete`, `clip.move`, `clip.resize`, `notes.add`, `notes.remove`, `notes.list`.
- Acceptance:
  - [ ] AC1: Each command changes `project.get` as specified (Catch2, one test per command)
  - [ ] AC2: Each mutating command is undoable (Catch2)

### T-016: Transport
- Status: todo
- Depends: T-005, T-006
- Attempts: 0/3
- Milestone: M1
- Description: Commands `transport.play`, `transport.stop`, `transport.setPosition`, `transport.setTempo`, `transport.setLoop`, `transport.get`.
- Acceptance:
  - [ ] AC1: In headless mode, after `play` the reported position advances; after `stop` it does not (integration test with timing tolerance)
  - [ ] AC2: Tempo change is undoable and reflected in `project.get` (Catch2)

### T-017: Built-in synth renders a MIDI clip
- Status: todo
- Depends: T-013, T-015
- Attempts: 0/3
- Milestone: M1
- Description: Command `device.addInstrument` with a built-in synth (Tracktion internal); render of a one-note clip matches a golden.
- Acceptance:
  - [ ] AC1: Rendering C4 for 1 bar through the default synth matches the golden file (golden test)
  - [ ] AC2: Rendering an empty MIDI clip produces silence (golden test)

### T-018: Per-process isolation of test temp and settings files
- Status: todo
- Depends: T-007
- Attempts: 0/3
- Milestone: M0
- Description: `tests/support/TestEngine.h` and other test helpers use shared temp/settings locations, so concurrent `vibe-tests` processes under `ctest -j` can collide (JUCE temp-file assertions seen in T-007 review). Give every test process its own directory (e.g. a unique temp root per process, used for Tracktion settings and temp files) and run the suite in parallel in CI.
- Acceptance:
  - [ ] AC1: `ctest --preset linux-debug -j8 --repeat until-fail:20` passes with no JUCE assertion (command output)
  - [ ] AC2: No test writes outside the system temp directory (tester checks `$HOME` and the repo for new files after a full run)
  - [ ] AC3: CI runs ctest with parallelism ≥ 2 (workflow file inspection + green run URL)
