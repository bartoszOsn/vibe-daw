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
- Status: done
- Depends: T-007, T-009
- Attempts: 0/3
- Milestone: M0
- Description: pnpm workspace; `mcp-server/` with the official MCP SDK over stdio; tools generated from `schema/`; first tools `get_project`, `create_track`, `list_tracks`.
- Acceptance:
  - [x] AC1: Vitest integration test starts headless engine + MCP server, calls `create_track` via an MCP client, then `list_tracks` returns the new track
  - [x] AC2: MCP `tools/list` contains exactly the tools defined in `schema/` marked `mcp: true` (Vitest)
  - [x] AC3: Following `claude mcp add` instructions in `mcp-server/README.md` in a fresh Claude Code config makes `claude mcp list` show the server as Connected, and the Vitest MCP-client tests pass (tester runs it, output in report; PM decision Q6)

### T-011: UI skeleton in the browser
- Status: done
- Depends: T-007, T-009
- Attempts: 0/3
- Milestone: M0
- Description: `ui/` Vite + React + TS app connecting to the engine over WebSocket, showing the track list and an "Add track" button. Playwright test setup that starts a headless engine.
- Acceptance:
  - [x] AC1: Playwright test: clicking "Add MIDI track" results in a new track in `track.list` from the engine
  - [x] AC2: A track created via RPC (as the agent would) appears in the UI within 500 ms (Playwright)
  - [x] AC3: Screenshot of the page attached to the report

### T-012: Desktop shell with WebView
- Status: done
- Depends: T-011, T-003
- Attempts: 0/3
- Milestone: M0
- Description: `app/` JUCE application: window with a WebView (WebView2 on Windows, WKWebView on macOS) loading the built `ui/`, engine running in-process.
- Acceptance:
  - [x] AC1: CI builds the app on Windows and macOS (Actions run URL)
  - [x] AC2: Windows CI job launches the app with `--smoke-test`, which loads the UI, receives `project.get` over the bridge and exits 0
  - [x] AC3: Manual check on Windows by PM listed under "Questions for PM" (not blocking `done`)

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
- Status: done
- Depends: T-005
- Attempts: 0/3
- Milestone: M0
- Description: Decompose PRD §4 into atomic tasks (≤ 1 day of agent work each) for M1–M4, with dependencies and measurable acceptance criteria; record decomposition assumptions in DECISIONS.md.
- Acceptance:
  - [x] AC1: Every PRD §4 item maps to ≥1 task (mapping table in report)
  - [x] AC2: `python3 scripts/backlog.py validate` exits 0 (no cycles, no unknown dependencies)
  - [x] AC3: Every new acceptance criterion names how it is verified (reviewer check)

## M1 — Arrangement (seed tasks; T-014 adds the rest)

### T-015: MIDI clips and notes
- Status: done
- Depends: T-009
- Attempts: 0/3
- Milestone: M1
- Description: Commands `clip.createMidi`, `clip.delete`, `clip.move`, `clip.resize`, `notes.add`, `notes.remove`, `notes.list`.
- Acceptance:
  - [x] AC1: Each command changes `project.get` as specified (Catch2, one test per command)
  - [x] AC2: Each mutating command is undoable (Catch2)

### T-016: Transport
- Status: done
- Depends: T-005, T-006, T-090
- Attempts: 0/3
- Milestone: M1
- Description: Commands `transport.play`, `transport.stop`, `transport.setPosition`, `transport.setTempo`, `transport.setTimeSignature`, `transport.setLoop`, `transport.get`. Headless playback runs on the T-090 real-time null device. All commands except `transport.get` are `mutates: true` (ADR-021 `mutates` rule: starting the transport is not allowed on `read` connections); `transport.get` is `mutates: false`. Tempo changes must keep clip and note positions in beats unchanged (Tracktion stores clip positions in seconds; remap the Edit, e.g. via the TempoSequence / EditTimecodeRemapperSnapshot), as Ableton does.
- Acceptance:
  - [x] AC1: In headless mode, after `play` the reported position advances; after `stop` it does not (integration test with timing tolerance)
  - [x] AC2: Tempo change is undoable and reflected in `project.get` (Catch2)

### T-017: Built-in synth renders a MIDI clip
- Status: done
- Depends: T-013, T-015
- Attempts: 0/3
- Milestone: M1
- Description: Command `device.addInstrument` with a built-in synth (Tracktion internal); render of a one-note clip matches a golden.
- Acceptance:
  - [x] AC1: Rendering C4 for 1 bar through the default synth matches the golden file (golden test)
  - [x] AC2: Rendering an empty MIDI clip produces silence (golden test)

### T-018: Per-process isolation of test temp and settings files
- Status: done
- Depends: T-007
- Attempts: 0/3
- Milestone: M0
- Description: `tests/support/TestEngine.h` and other test helpers use shared temp/settings locations, so concurrent `vibe-tests` processes under `ctest -j` can collide (JUCE temp-file assertions seen in T-007 review). Give every test process its own directory (e.g. a unique temp root per process, used for Tracktion settings and temp files) and run the suite in parallel in CI.
- Acceptance:
  - [x] AC1: `ctest --preset linux-debug -j8 --repeat until-fail:20` passes with no JUCE assertion (command output)
  - [x] AC2: No test writes outside the system temp directory (tester checks `$HOME` and the repo for new files after a full run)
  - [x] AC3: CI runs ctest with parallelism ≥ 2 (workflow file inspection + green run URL)

## M1 — Arrangement (continued, planned in T-014)

Conventions for M1–M4 tasks (ADR-021): positions and lengths are in beats (quarter notes, `number`, 0 = song start); every
command lives in `schema/commands/` with handler, undo test (if undoable) and RPC exposure; MCP tools follow
from `mcp: true`; UI tasks only call existing commands and are verified with Playwright against a headless engine.

### T-019: Note editing commands
- Status: done
- Depends: T-015
- Attempts: 0/3
- Milestone: M1
- Description: Commands `notes.update` (change pitch, start, length, velocity, mute of notes by id), `notes.quantize` (snap note starts, optionally ends, to a grid with strength 0–1) and `notes.transpose` (semitones). All undoable, `mcp: true`.
- Acceptance:
  - [x] AC1: Each command changes `notes.list` output exactly as specified in its schema, including out-of-range pitch/velocity rejected with `invalid_params` (Catch2, one test per command)
  - [x] AC2: Each command followed by `edit.undo` restores `notes.list` and `project.get` byte-for-byte (Catch2)
  - [x] AC3: `notes.quantize` with grid 1/16 and strength 1 moves a note at beat 1.07 to 1.0 and with strength 0.5 to 1.035 (Catch2)

### T-020: Clip editing commands
- Status: done
- Depends: T-015
- Attempts: 0/3
- Milestone: M1
- Description: Commands `clip.duplicate` (copy to a position/track, default right after the source), `clip.split` (at a beat, notes divided between the two clips), `clip.update` (name, color, muted). All undoable, `mcp: true`.
- Acceptance:
  - [x] AC1: Each command changes `project.get` and `notes.list` as specified in its schema (Catch2, one test per command)
  - [x] AC2: Splitting a 4-beat clip at beat 2 yields two clips of 2 beats whose notes together equal the original notes (a note crossing the split is shortened in the first clip and not duplicated) (Catch2)
  - [x] AC3: Each command is undoable (Catch2)

### T-021: Audio file import into the project
- Status: done
- Depends: T-008, T-009, T-013
- Attempts: 0/3
- Milestone: M1
- Description: Command `clip.importAudio {trackId, filePath, start}` creating an audio clip on an audio track. The file (WAV, AIFF, FLAC) is copied once into the project's `audio/` folder under a content hash name (ARCHITECTURE §6), so identical files are stored once. `project.save` to a new path ("save as") copies the referenced audio (closes the ADR-020 consequence). Undoable (undo removes the clip; the stored file may stay).
- Acceptance:
  - [x] AC1: Importing a 1 s 440 Hz WAV at beat 4 creates a clip with the source length in beats at 120 BPM (2 beats) and an offline render matches a golden (golden test)
  - [x] AC2: Importing the same file twice stores exactly one file in `audio/`; an unsupported or missing file returns `invalid_params`/`not_found` and changes nothing (Catch2)
  - [x] AC3: Save-as to a new folder, then open from it after deleting the source file, renders identically (Catch2 + golden)
  - [x] AC4: Import is undoable (Catch2)

### T-022: Audio clip properties
- Status: done
- Depends: T-020, T-021
- Attempts: 0/3
- Milestone: M1
- Description: `clip.move`, `clip.resize`, `clip.split`, `clip.duplicate` and `clip.update` (name, color, muted) work on audio clips, and MIDI-only commands (`notes.*`) return `invalid_params` instead of `clip_not_found` for an audio clip id (T-021 review); new commands `clip.setGain` (dB), `clip.setFades` (fade-in/out length in beats) and `clip.setOffset` (start offset into the source, i.e. trimming the start). Undoable. Also investigate the T-021 finding that Tracktion plays audio clips 2 samples late with a ~6 ms resampler start-up glitch even at the source sample rate (tests/goldens/README.md); fix or compensate if feasible, otherwise record why in an ADR. After save-as, make sure live playback reads audio from the new folder (rebuild the playback graph).
- Acceptance:
  - [x] AC1: Clip gain -6 dB lowers the rendered peak by 6.0 ± 0.1 dB (Catch2 on render)
  - [x] AC2: A 1-beat fade-in renders a ramp: the first sample is 0 and the RMS of the first quarter of the fade is below the RMS of the last quarter (golden test)
  - [x] AC3: Offset and split on an audio clip render the expected part of the source (golden test)
  - [x] AC4: Each new command is undoable (Catch2)

### T-023: Audio waveform peaks query
- Status: done
- Depends: T-021
- Attempts: 0/3
- Milestone: M1
- Description: Query command `clip.getPeaks {clipId, pointsPerBeat}` returning per-channel min/max pairs for drawing waveforms (cached per audio file in an engine-owned cache, which does not count as writing files under the ADR-021 `mutates` rule). Not undoable, `mutates: false`.
- Acceptance:
  - [x] AC1: For a full-scale square-wave file the peaks are ±1.0 ± 0.01 in every bucket; for a silent file all 0 (Catch2)
  - [x] AC2: The number of points equals ceil(clip length in beats × pointsPerBeat) and respects clip offset and gain (Catch2)
  - [x] AC3: A second call for the same file does not re-read it (cache hit counter in a Catch2 test)

### T-024: Engine-enforced permission levels
- Status: done
- Depends: T-007, T-010
- Attempts: 0/3
- Milestone: M1
- Description: PRD §3 autonomy levels. Each RPC connection has an access level `full` or `read` (chosen at connect time, e.g. query parameter); the engine rejects commands with `mutates: true` on `read` connections with error `permission_denied`. Which commands are `mutates: true` follows the ADR-021 `mutates` rule (anything that changes the project, writes files at a caller-chosen path, changes engine settings or devices, or controls transport or recording). The MCP server gets `--read-only`, which connects with `read` and lists only non-mutating tools.
- Acceptance:
  - [x] AC1: On a `read` connection every `mutates: true` command in the schema returns `permission_denied` and `project.get` is unchanged; queries succeed (integration test iterating the schema)
  - [x] AC2: MCP server with `--read-only`: `tools/list` contains only `mutates: false` tools, and a raw `track.create` sent by a test client on that connection is still refused by the engine (Vitest)
  - [x] AC3: Default access stays `full`, existing RPC/MCP tests pass unchanged (full test suite)

### T-025: UI-to-MCP parity check
- Status: done
- Depends: T-010, T-011
- Attempts: 0/3
- Milestone: M1
- Description: PRD §8 "every UI operation is available through MCP". All UI engine calls go through one typed client using generated command names; a check script collects every command the UI calls and fails if one is not in `schema/` with `mcp: true`. Runs in `pnpm test` and CI.
- Acceptance:
  - [x] AC1: The check passes on the current tree and fails (non-zero, naming the command) when a test fixture calls a command with `mcp: false` or an unknown name (Vitest)
  - [x] AC2: An ESLint rule or the check itself rejects raw WebSocket sends outside the typed client (Vitest/ESLint fixture)
  - [x] AC3: CI runs the check (workflow file inspection + green run URL)

### T-026: UI layout and theme
- Status: done
- Depends: T-011
- Attempts: 0/3
- Milestone: M1
- Description: Ableton-like dark layout: transport bar on top, browser sidebar on the left, arrangement in the centre, detail panel (piano roll / devices) at the bottom; panels resizable and collapsible; design tokens (colors, spacing, fonts) in one place.
- Acceptance:
  - [x] AC1: Playwright test finds the four regions by test id at 1280×800 and 1920×1080 with no overlap (bounding boxes)
  - [x] AC2: Dragging the splitter changes the detail panel height and the value survives a reload (Playwright)
  - [x] AC3: Screenshots at both sizes attached to the report and reviewed for Ableton-like layout (reviewer check)

### T-027: Arrangement view
- Status: done
- Depends: T-026, T-015, T-016
- Attempts: 0/3
- Milestone: M1
- Description: Timeline ruler in bars.beats derived from tempo and time signature, one lane per track, clips drawn at their positions with name and a MIDI note preview, horizontal zoom (Ctrl+wheel, +/-) and scroll, vertical scroll. Read-only view driven by `project.get` / `project.changed` and `notes.list`.
- Acceptance:
  - [x] AC1: A clip created via RPC at beat 4 (0-based) with length 4 appears within 500 ms with its left edge at the x of bar 2 in 4/4 (±1 px) (Playwright)
  - [x] AC2: Zooming in doubles the pixel width of a clip (±1 px) and keeps the bar under the mouse fixed (Playwright)
  - [x] AC3: Changing the time signature to 3/4 via RPC relabels the ruler (bar 2 starts at beat 3) (Playwright)
  - [x] AC4: Screenshot of a 4-track arrangement with MIDI clips attached to the report (reviewer check)

### T-028: Clip editing in the arrangement UI
- Status: done
- Depends: T-027, T-020
- Attempts: 0/3
- Milestone: M1
- Description: Select clips (click, Shift/Ctrl multi-select), double-click empty MIDI lane creates a 1-bar clip, drag to move (grid snap, Alt disables snap), drag edges to resize, Delete, Ctrl+D duplicate, Ctrl+E split at the clicked position, drag a clip to another track. All via commands.
- Acceptance:
  - [x] AC1: Each gesture results in the expected engine state in `project.get` (one Playwright test per gesture)
  - [x] AC2: Moving a clip with snap at 1/16 lands on a 0.25-beat multiple (Playwright)
  - [x] AC3: Each gesture is a single undo step: one `edit.undo` RPC restores the previous `project.get` (Playwright)

### T-029: Track headers UI
- Status: done
- Depends: T-027
- Attempts: 0/3
- Milestone: M1
- Description: Track header column: name, kind icon, selection; add MIDI/audio track (menu and Ctrl+Shift+T / Ctrl+T), rename on double-click, delete via context menu or Delete, drag to reorder. Uses T-009 commands.
- Acceptance:
  - [x] AC1: Add, rename, delete and reorder each produce the expected `track.list` result (Playwright, one test per action)
  - [x] AC2: A track renamed via RPC updates the header within 500 ms (Playwright)

### T-030: Piano roll view
- Status: done
- Depends: T-027
- Attempts: 0/3
- Milestone: M1
- Description: Double-clicking a MIDI clip opens it in the detail panel: piano keyboard (note names), time grid in bars.beats, notes drawn with velocity shading, horizontal/vertical zoom and scroll; view initially scrolled to the clip's notes.
- Acceptance:
  - [x] AC1: Notes added via RPC appear at the correct pitch row and x position (±1 px) within 500 ms (Playwright)
  - [x] AC2: Opening a clip whose notes are C5–E5 shows those rows without manual scrolling (Playwright)
  - [x] AC3: Screenshot attached to the report (reviewer check)

### T-031: Piano roll editing
- Status: done
- Depends: T-030, T-019
- Attempts: 1/3
- Milestone: M1
- Description: Draw mode (click adds a note of the grid length), select (click, box select, Ctrl+A), drag to move (time and pitch), drag right edge to resize, Delete, velocity lane editing, quantize button (Ctrl+U), arrow keys move by grid/semitone. All via `notes.*` commands. Also from the T-030 review: make clips focusable with Enter opening the piano roll, give the note area tabIndex and accessible labels for notes.
- Acceptance:
  - [x] AC1: Each edit gesture produces the expected `notes.list` result (Playwright, one test per gesture)
  - [x] AC2: Moving 3 selected notes up one octave is a single undo step (Playwright + `edit.undo`)
  - [x] AC3: Velocity lane drag sets velocity to the value under the pointer ±2 (Playwright)

### T-032: Transport bar UI
- Status: done
- Depends: T-026, T-027, T-016
- Attempts: 0/3
- Milestone: M1
- Description: Play/stop (Space), position display (bars.beats.sixteenths), editable tempo and time signature fields, loop toggle and loop brace in the ruler, playhead in the arrangement during playback (polls `transport.get` or a transport notification at ≥ 20 Hz), click on ruler sets the position.
- Acceptance:
  - [x] AC1: Pressing Space starts playback (engine `transport.get` reports playing) and the playhead x increases over 1 s; Space again stops it (Playwright with headless engine)
  - [x] AC2: Typing 100 in the tempo field sets `project.get.tempoBpm` to 100 (Playwright)
  - [x] AC3: Dragging the loop brace from bar 1 to bar 3 sets the loop range 0–8 beats in `transport.get` (Playwright)

### T-033: Audio clips in the UI
- Status: done
- Depends: T-027, T-022, T-023
- Attempts: 0/3
- Milestone: M1
- Description: Waveforms drawn from `clip.getPeaks`; "Import audio…" action on audio tracks (absolute path input in browser mode, native dialog via the T-035 bridge in the app); gain and fade handles on audio clips. Moving/resizing works as in T-028.
- Acceptance:
  - [x] AC1: Importing a test WAV through the UI creates a clip in `project.get` and draws a non-empty waveform (Playwright + screenshot)
  - [x] AC2: Dragging the fade-in handle sets the fade length in `project.get` (Playwright)
  - [x] AC3: Screenshot of audio and MIDI clips side by side attached to the report (reviewer check)

### T-034: Undo/redo and file operations in the UI
- Status: done
- Depends: T-026, T-008
- Attempts: 1/3
- Milestone: M1
- Description: Ctrl+Z / Ctrl+Shift+Z (Ctrl+Y) and Edit menu calling `edit.undo`/`edit.redo`; File menu New/Open/Save/Save As (path prompt in browser mode, native dialog through the T-035 bridge in the app); window/page title shows project name and an unsaved-changes marker (engine exposes `dirty` in `project.get`). Note from T-022: `project.open` writes `proxyAllowed = 0` on legacy audio clips without undo; this must not leave `dirty: true` after open.
- Acceptance:
  - [x] AC1: Create track, Ctrl+Z, Ctrl+Shift+Z leaves exactly the states before/after in `track.list` (Playwright)
  - [x] AC2: Save As to a temp path, New, Open restores the project (`project.get` equal apart from path) (Playwright)
  - [x] AC3: `dirty` is false after save/open/new and true after any mutating command (Catch2 + Playwright title check)

### T-035: Desktop shell native file bridge
- Status: done
- Depends: T-012, T-033, T-034
- Attempts: 0/3
- Milestone: M1
- Description: The app exposes `window.vibeNative` to the UI: native open/save dialogs and OS file drag-and-drop (paths of dropped files). UI uses it for Open/Save As/Import audio when present and falls back to path prompts in the browser. Dropping a WAV on an audio track imports it.
- Acceptance:
  - [x] AC1: With a mocked `window.vibeNative` returning a path, Open, Save As and Import audio use the mocked dialogs, and dropping a mocked file on an audio track calls `clip.importAudio` with that path (Playwright)
  - [x] AC2: Windows CI `--smoke-test=bridge` checks that the bridge object exists in the WebView and answers a ping (Actions run URL)
  - [x] AC3: Manual check on Windows by PM listed in the report for "Questions for PM" (not blocking `done`)

### T-036: MCP integration scenario for M1
- Status: done
- Depends: T-010, T-016, T-017, T-019, T-020, T-022, T-089
- Attempts: 0/3
- Milestone: M1
- Description: Vitest test with a scripted MCP client against a headless engine that builds a short song only through MCP tools: tempo, two MIDI tracks with synth, clips, notes, quantize, duplicate, an imported audio clip, loop, save; then checks `project.get` and renders. Also checks every M1 command with `mcp: true` is listed as a tool with a non-empty description.
- Acceptance:
  - [x] AC1: The scripted session produces the expected `project.get` snapshot (stored fixture, ids normalized) (Vitest)
  - [x] AC2: A render of the resulting project is not silent (peak > -30 dBFS) and has the expected length ±1 sample (Vitest calling `project.render`, T-089, via MCP and reading the WAV)
  - [x] AC3: Every command in `schema/` with `mcp: true` appears in `tools/list` with a description ≥ 20 characters and an input schema (Vitest)

### T-037: Real-AI scenario M1 and harness
- Status: done
- Depends: T-036
- Attempts: 0/3
- Milestone: M1
- Description: Harness `tests/ai/run-scenario.sh <name>` starting a headless engine, writing an MCP config and running `claude -p` with a scenario prompt from `tests/ai/<name>.md`, then a checker script asserting project state. Scenario M1: "create a 4-bar loop at 100 BPM: a MIDI track with a synth playing a C–Am–F–G chord progression, one chord per bar, and a bass line on a second track". Not run in CI (needs an AI subscription).
- Acceptance:
  - [x] AC1: Checker asserts tempo 100, ≥ 2 MIDI tracks each with an instrument, chord notes matching C, Am, F, G per bar (pitch classes), bass notes in octave ≤ 3 (tester runs the scenario; transcript excerpt + checker output in report)
  - [x] AC2: Checker fails on a hand-made wrong project (e.g. tempo 120) (unit test of the checker, Vitest or pytest)
  - [x] AC3: `tests/ai/README.md` documents how to run scenarios locally (file inspection)

### T-089: Offline project render command
- Status: done
- Depends: T-006, T-007, T-016
- Attempts: 0/3
- Milestone: M1
- Description: Command `project.render {path, range?: song|loop|{start, end}, sampleRate?: 44100|48000}` rendering the master offline (ADR-012 `renderToWav`) to a 32-bit float stereo WAV at an absolute caller-chosen path; returns `{path, lengthSamples, sampleRate, peakDb}`. Range defaults to `song` (0 to end of the last clip); `loop` uses the T-016 loop range; ranges in beats. Not undoable, `mutates: true` (writes a file at a caller-chosen path, ADR-021 `mutates` rule), `mcp: true`. Used by the scripted MCP scenarios (T-036, T-057), T-072 and later by `export.audio` (T-083).
- Acceptance:
  - [x] AC1: Rendering a one-note synth project via RPC writes a WAV identical (within 1e-6 per sample) to `vibe::renderToWav` of the same edit (integration test)
  - [x] AC2: Range `{start: 0, end: 4}` at 120 BPM / 48 kHz yields exactly 96000 samples ±1; range `loop` yields the loop length ±1 sample (Catch2)
  - [x] AC3: A relative path, a path in a missing directory or an existing directory returns a structured error (`invalid_params` / `io_error` with data.path) and writes nothing (Catch2)
  - [x] AC4: `project.get` and the undo history are unchanged after a render, and the command is listed as an MCP tool (Catch2 + Vitest)

### T-090: Real-time null audio device for headless playback
- Status: done
- Depends: T-006
- Attempts: 0/3
- Milestone: M1
- Description: ADR-012 leaves live playback without a device open. In headless mode (`--headless`) and in tests the engine uses a null audio device: no hardware, output discarded, its own high-priority thread calling the audio callback with the configured buffer size (default 48 kHz / 256 samples) paced by a monotonic clock, so transport, meters and recording run at real-time rate. Tracktion's DeviceManager uses it via a custom `juce::AudioIODeviceType`. An overrun counter (callback took longer than its buffer period) is exposed internally for T-051. The audio thread rules apply (no allocation/locks/logging/I/O in the callback).
- Acceptance:
  - [x] AC1: With no audio hardware (Linux CI container), playing a test edit through Tracktion's `TransportControl` for 3 s wall-clock advances the position by 3.0 s ± 3 % (Catch2 with timing tolerance)
  - [x] AC2: Callback count × buffer size over 3 s equals 3 s × sample rate ± 3 %, at 44.1 and 48 kHz (Catch2)
  - [x] AC3: Closing the device joins its thread within 500 ms; the device can be reopened afterwards and runs again (Catch2)
  - [x] AC4: The callback path has no locks, allocation or I/O (reviewer check)

### T-091: Default audio output in the desktop app
- Status: done
- Depends: T-012, T-016, T-090
- Attempts: 0/3
- Milestone: M1
- Description: The desktop app (not headless) opens the system default audio output device at startup (WASAPI shared mode on Windows, CoreAudio on macOS) so the PM hears playback from M1 on; if no output device can be opened it falls back to the T-090 null device and logs the reason. Device selection commands come later (T-070); `transport.get` gains a read-only `audioOutput {name, type, sampleRate, bufferSize, isNull}` field.
- Acceptance:
  - [x] AC1: Windows CI `--smoke-test=audio-output` starts the app and reports via `transport.get` either a real output device or `isNull: true` with a logged fallback reason, and exits 0 (Actions run URL)
  - [x] AC2: In headless mode `transport.get.audioOutput.isNull` is true and no system device is opened (integration test)
  - [x] AC3: Manual check on Windows by PM: pressing Space in the app plays an audible synth clip; listed under "Questions for PM" (not blocking `done`)

### T-093: Desktop window fits the screen on first launch
- Status: done
- Depends: T-012
- Attempts: 0/3
- Milestone: M1
- Description: PM manual check of T-012 (Q7, 2026-12-19): on Windows the app window opens larger than the monitor, so the title bar and part of the UI are cut off until the window is maximised with a keyboard shortcut. On first launch the window must fit inside the work area of the display it opens on (e.g. `juce::Desktop::getDisplays().getPrimaryDisplay()->userArea`, scaled for DPI), be centred, and never exceed it; a preferred default size is used when it fits. Keep a sensible minimum size. Remembering the last window position/size is out of scope.
- Acceptance:
  - [x] AC1: A unit test of the window-bounds function: for display work areas 1280x720, 1366x768, 1920x1080 and 3840x2160 at scale 1.0, 1.25, 1.5 and 2.0, the resulting bounds lie fully inside the work area and the title bar is visible (Catch2)
  - [x] AC2: The Windows CI smoke test logs the window bounds and the display work area, and the bounds lie inside it (Actions run URL)
  - [x] AC3: PM re-checks on Windows that the window opens fully visible (listed under "Questions for PM", not blocking `done`)

### T-094: Audio clip fades follow tempo changes
- Status: done
- Depends: T-022
- Attempts: 0/3
- Milestone: M1
- Description: Follow-up from T-022 review. `clip.setFades` takes beats but Tracktion stores fade lengths in seconds, converted at the clip-start tempo, so a later tempo change alters the fade length in beats. Keep fades stable in beats across `transport.setTempo` (re-derive seconds on tempo change, or store beats in the model and convert on sync). Also make `clip.setOffset` reject a remaining length below the minimum clip length that `clip.split` uses (today ~1e-6 beats is accepted).
- Acceptance:
  - [x] AC1: Set a 1-beat fade-in at 120 BPM, change tempo to 60 BPM: `project.get` still reports fadeIn 1 beat and the render ramps over 1 beat (Catch2)
  - [x] AC2: `clip.setOffset` leaving less than the minimum clip length returns `invalid_params` (Catch2)
  - [x] AC3: Tempo change + fade change is undoable step by step (Catch2)

### T-095: Transport and track header interaction polish
- Status: done
- Depends: T-032, T-029
- Attempts: 0/3
- Milestone: M1
- Description: Follow-ups from T-029/T-032 reviews. (1) Move the loop by dragging the brace body with Alt held (plain drag in the strip still draws a new range, as T-032 AC3 requires). (2) Space must activate a focused context-menu item instead of toggling playback (skip targets inside `[role="menu"]`). (3) Loop button uses the newest of project and transport-store state so a click right after an agent toggle is not a no-op. (4) T-029 minors: clear the header focus request once applied; ignore key repeat for Ctrl+T/Ctrl+Shift+T; recompute the drag source index at drop; focusable fallback in a context menu with all items disabled; clear rename state on disconnect.
- Acceptance:
  - [x] AC1: Alt+dragging the loop brace from bar 1 to bar 2 moves a 0–16 loop to 4–20 in `transport.get` (Playwright)
  - [x] AC2: With a track context menu open and an item focused, Space activates the item and `transport.get.playing` stays false (Playwright)
  - [x] AC3: Holding Ctrl+T (key repeat) adds exactly one track (Playwright)

### T-096: Non-ASCII text in shell events on Linux
- Status: done
- Depends: T-034
- Attempts: 1/3
- Milestone: M2
- Description: On Linux (WebKitGTK) JUCE builds a `juce::String` from raw UTF-8 bytes of WebView messages (`juce_WebBrowserComponent_linux.cpp`), so the window title "Untitled — Vibe DAW" (em dash, T-034) hits JUCE debug assertions in `juce_String.cpp`. Make shell events and native-function payloads safe for non-ASCII text on all platforms (e.g. escape non-ASCII as `\uXXXX` in JSON before it crosses the bridge), and convert the injected T-035 bridge script with `CharPointer_UTF8` or reject non-ASCII at build time.
- Acceptance:
  - [x] AC1: `xvfb-run "Vibe DAW" --smoke-test` on Linux debug logs no `juce_String.cpp` assertion and exits 0 (log in report)
  - [x] AC2: A window title with non-ASCII characters (e.g. "Piosenka żółw — Vibe DAW") reaches the native window unchanged (Catch2 on the payload decoding helper)

### T-097: Flaky JUCE thread-stop assertion at test shutdown on Windows
- Status: done
- Depends: T-017
- Attempts: 0/3
- Milestone: M2
- Description: Windows CI run 50591124669 (develop fa3526c) failed two unrelated Catch2 tests ("T-040 AC1 device.addInstrument accepts any instrument ..." and "T-015 AC1 notes.remove removes notes by id") with `JUCE Assertion failure in threads/juce_Thread.cpp:265` during engine teardown (after "Cleaning up temp files.."), followed by "Detected memory leaks!". ADR-042 already stops Tracktion's job pool explicitly; some other thread (candidates: MIDI device scanning/"Updating MIDI I/O devices", plugin scanning, audio device, VST3 hosting threads) still misses its stop timeout under load. Find which thread, make engine shutdown deterministic, and keep the assertion-as-failure policy.
- Acceptance:
  - [x] AC1: Root cause identified and documented in the report (which thread, why it misses the timeout)
  - [x] AC2: Three consecutive Windows CI runs of the full ctest suite on develop show no `juce_Thread.cpp` assertion (Actions run URLs)
  - [x] AC3: A Linux test that tears down an engine while the suspected thread is busy passes 50 runs in a row (Catch2, `--repeat` or loop)

### T-098: Windows test engine priority and remaining 2 s Tracktion threads
- Status: done
- Depends: T-097
- Attempts: 2/3
- Milestone: M2
- Description: Follow-up of T-097 (ADR-042 update). (1) On Windows `Thread::startRealtimeThread` (used by the null audio device) calls `Process::setPriority(RealtimePriority)`, moving whole test processes into the realtime priority class, which can starve low-priority threads of parallel ctest processes. In tests/headless, start the null device thread without raising the process priority class (e.g. `Priority::highest` on Windows) and record the decision; keep real-device playback unchanged unless measured. (2) Tracktion's private "Preview Buffer" (`AudioFileCache` background reader) and "Audio file decompressing" (`BufferedAudioFileManager`) TimeSliceThreads also stop with a 2 s kill; find whether any path (e.g. FLAC clips) starts them and stop them deterministically before engine destruction (Tracktion patch or public API) if so. (3) Strengthen the T-097 AC3 test: block the thumbnail client until a timestamp taken at the start of teardown + 2600 ms, so it cannot pass without the fix on a slow machine.
- Acceptance:
  - [x] AC1: On Windows the test process priority class stays NORMAL after the null device starts (Catch2, `GetPriorityClass`)
  - [x] AC2: A test playing a FLAC clip and tearing down the engine under a busy background thread passes 50 runs on Linux without a `juce_Thread.cpp` assertion, or the report shows these threads are never started (Catch2/report)

## M2 — Sound (VST3 hosting, built-ins, mixer)

### T-038: Test VST3 plugins
- Status: done
- Depends: T-002
- Attempts: 0/3
- Milestone: M2
- Description: JUCE-built VST3 plugins in `tests/plugins/`, built with the test target on Linux/Windows/macOS: `VibeTestSynth` (instrument, deterministic sine per note, velocity-scaled, one `gain` parameter, two factory programs), `VibeTestGain` (effect, `gainDb` parameter -60..+12 dB, state save/restore), `VibeTestCrash` (crashes on instantiation, only for scan robustness tests).
- Acceptance:
  - [x] AC1: `cmake --build` produces the three `.vst3` bundles in a known build path on Linux (command output) and on Windows CI (Actions run URL)
  - [x] AC2: `VibeTestGain` loaded with JUCE's VST3 format and set to -6 dB attenuates a 0 dBFS sine by 6.0 ± 0.05 dB (Catch2)
  - [x] AC3: Note A4 rendered through `VibeTestSynth` has a 440 ± 2 Hz fundamental (Catch2)

### T-039: Plugin scanning and catalogue
- Status: done
- Depends: T-038, T-005
- Attempts: 0/3
- Milestone: M2
- Description: Commands `plugins.scan {paths?}` (default system VST3 folders plus configured paths; scanning in a child process so a crashing plugin cannot take the engine down) and `plugins.list` (id, name, vendor, format, category instrument/effect, built-in flag). Built-in Tracktion devices are listed alongside. Known-plugin list persists in engine settings. `plugins.scan` is `mutates: true` (it changes engine settings, ADR-021 `mutates` rule); `plugins.list` is `mutates: false`.
- Acceptance:
  - [x] AC1: Scanning the test plugin folder lists `VibeTestSynth` as instrument and `VibeTestGain` as effect (Catch2 or RPC integration test)
  - [x] AC2: Scanning a folder containing `VibeTestCrash` completes, the engine keeps answering RPC, and the plugin is reported in a `failed` list (integration test)
  - [x] AC3: After restarting the engine with the same settings folder `plugins.list` still contains the scanned plugins without rescanning (integration test)

### T-040: Device chain commands
- Status: done
- Depends: T-017, T-039
- Attempts: 0/3
- Milestone: M2
- Description: Generalise T-017's `device.addInstrument` to accept any instrument id from `plugins.list` (built-in or VST3); add `device.addEffect {trackId, pluginId, index?}`, `device.remove`, `device.move`, `device.setBypass`. Each track's devices (id, pluginId, name, bypassed) appear in `project.get`. Undoable.
- Acceptance:
  - [x] AC1: Each command changes `project.get` as specified (Catch2, one test per command)
  - [x] AC2: Each command is undoable (Catch2)
  - [x] AC3: A MIDI track with `VibeTestSynth` + `VibeTestGain` renders a golden; with the gain device bypassed it renders the synth golden (golden test)
  - [x] AC4: Adding an effect id as instrument, or an unknown id, returns `invalid_params` (Catch2)

### T-041: Device parameters
- Status: done
- Depends: T-040
- Attempts: 0/3
- Milestone: M2
- Description: Commands `device.listParameters` (id, name, normalized value, display text, range, unit), `device.getParameter`, `device.setParameter` (normalized 0–1 or a plain value in the parameter's unit). `setParameter` undoable; consecutive changes of one parameter coalesce into one undo step within one command call only. Follow ADR-063: parameter changes from plugin UIs are persisted at save time without undo actions; store plugin state outside undo before any plugin removal (incl. `track.delete`).
- Acceptance:
  - [x] AC1: Setting `VibeTestGain.gainDb` to -6 lowers the rendered peak by 6.0 ± 0.1 dB (Catch2 on render)
  - [x] AC2: `listParameters` for a built-in synth and for `VibeTestSynth` returns ≥ 1 parameter with name, value and display text (Catch2)
  - [x] AC3: `setParameter` is undoable; an out-of-range value returns `invalid_params` (Catch2)

### T-042: Plugin state persistence and presets
- Status: done
- Depends: T-041
- Attempts: 0/3
- Milestone: M2
- Description: Device state (VST3 and built-in) is saved with the project and restored on open. Commands `device.listPresets` (factory programs and `.vstpreset` files from the standard VST3 preset folders) and `device.loadPreset` (undoable).
- Acceptance:
  - [x] AC1: Set parameters on `VibeTestGain` and a built-in synth, save, open: `device.listParameters` values are identical and the render matches (Catch2 + golden)
  - [x] AC2: `device.listPresets` on `VibeTestSynth` lists its two programs; loading the second changes the rendered output (Catch2)
  - [x] AC3: `device.loadPreset` is undoable (Catch2)

### T-043: Open-source VST3 hosting check
- Status: done
- Depends: T-040
- Attempts: 1/3
- Milestone: M2
- Description: ARCHITECTURE §8 "one open-source plugin". A CI job (Linux, Windows) downloads a pinned GPL-compatible open-source VST3 instrument (candidate: Surge XT, GPLv3; not committed to the repo), scans it, adds it to a track and renders a note. To save Actions minutes (ADR-014) the job runs only on a weekly schedule and on `workflow_dispatch`, never on push/PR.
- Acceptance:
  - [x] AC1: The job downloads a pinned version verified by SHA-256 and is triggered only by `schedule` and `workflow_dispatch` (workflow file inspection)
  - [x] AC2: The render of one note is not silent (peak > -40 dBFS) and the engine exits cleanly (URL of a `workflow_dispatch` run, Linux and Windows)
  - [x] AC3: The plugin's license is recorded in DECISIONS.md by the orchestrator (assumption listed in the report)

### T-044: Plugin editor windows in the app
- Status: done
- Depends: T-012, T-040
- Attempts: 0/3
- Milestone: M2
- Description: Commands `device.openEditor` / `device.closeEditor` open a native window with the plugin's GUI in the desktop app (`mutates: false`: a window changes neither the project, files, settings nor transport, ADR-021 `mutates` rule; parameter changes made in the GUI go through the normal undoable path); in headless mode they return `not_supported`.
- Acceptance:
  - [x] AC1: Headless engine returns `not_supported` for `device.openEditor` (Catch2)
  - [x] AC2: Windows CI `--smoke-test=plugin-editor` opens and closes the `VibeTestGain` editor and exits 0 (Actions run URL)
  - [x] AC3: Manual check on Windows by PM listed for "Questions for PM" (not blocking `done`)

### T-045: Built-in instruments
- Status: done
- Depends: T-040, T-041, T-021
- Attempts: 0/3
- Milestone: M2
- Description: Built-in instrument set: the T-017 synth (Tracktion 4OSC) and a Sampler (Vibe's own lock-free `BuiltinSamplerPlugin`, ADR-071; originally planned as Tracktion SamplerPlugin) usable as a single-sample instrument or a drum kit. Command `sampler.setSounds {deviceId, sounds: [{filePath, rootNote, lowNote, highNote, gainDb}]}` (files imported into the project's `audio/` like T-021). Undoable.
- Acceptance:
  - [x] AC1: A sampler with a sine sample at root C4 played at C5 renders an octave higher (fundamental ratio 2.0 ± 0.01) (Catch2 on render)
  - [x] AC2: A drum-kit mapping of three samples on C1, D1, F#1 renders a golden for a one-bar pattern (golden test)
  - [x] AC3: Sampler sounds survive save/open with the source files deleted (Catch2 + golden)
  - [x] AC4: `sampler.setSounds` is undoable (Catch2)

### T-046: Built-in audio effects
- Status: done
- Depends: T-040, T-041
- Attempts: 0/3
- Milestone: M2
- Description: Built-in effects exposed through `plugins.list` and `device.addEffect`: EQ (Tracktion Equaliser), compressor, reverb, delay, chorus, low/high-pass filter. Parameters reachable with `device.setParameter`.
- Acceptance:
  - [x] AC1: Each effect with fixed parameters renders a golden from a fixed input (golden test per effect)
  - [x] AC2: EQ low-shelf +6 dB at 100 Hz raises a 50 Hz sine by 6 ± 0.5 dB and a 5 kHz sine by < 0.5 dB (Catch2 on render)
  - [x] AC3: Compressor at threshold -20 dB, ratio 4:1, attack ≤ 1 ms, release 100 ms, no make-up gain: a 2 s 1 kHz sine at 0 dBFS peak has a steady-state output peak (last 500 ms) of -15.0 ± 1.5 dBFS (static curve: 20 dB over threshold × (1 − 1/4) = 15 dB gain reduction), and a -30 dBFS sine changes by < 0.5 dB (Catch2 on render)

### T-047: Mixer channel commands
- Status: done
- Depends: T-017
- Attempts: 0/3
- Milestone: M2
- Description: Commands `mixer.setVolume` (dB, -inf..+6), `mixer.setPan` (-1..1, constant-power law documented), `track.setMute`, `track.setSolo`. Values appear per track in `project.get`. Undoable.
- Acceptance:
  - [x] AC1: Volume -6 dB lowers the rendered peak by 6.0 ± 0.1 dB (Catch2 on render)
  - [x] AC2: Pan -1 makes the right channel silent (peak < -90 dBFS) (Catch2 on render)
  - [x] AC3: With two tracks, solo on track A renders only A; mute on A renders only B (golden tests)
  - [x] AC4: Each command is undoable (Catch2)

### T-048: Return tracks and sends
- Status: done
- Depends: T-047, T-040
- Attempts: 0/3
- Milestone: M2
- Description: `track.create` gains kind `return`; commands `send.add {trackId, returnTrackId, levelDb, preFader}`, `send.setLevel`, `send.remove`. Returns have volume/pan/mute/solo and a device chain. Sends and returns appear in `project.get`. Undoable.
- Acceptance:
  - [x] AC1: A post-fader send at -6 dB to an empty return raises the master peak by 20·log10(1.501) = 3.53 ± 0.1 dB over the dry track alone (Catch2 on render)
  - [x] AC2: A pre-fader send still feeds the return when track volume is -inf; a post-fader send does not (Catch2 on render)
  - [x] AC3: Each command is undoable and a send to a non-return track returns `invalid_params` (Catch2)

### T-049: Master channel
- Status: done
- Depends: T-047, T-040
- Attempts: 0/3
- Milestone: M2
- Description: The master appears in `project.get` with volume, pan and a device chain; mixer and device commands accept `trackId: "master"`. New projects start with master volume 0 dB (Tracktion's default `Edit::Options::defaultMasterVolumedB` is -3 dB, which made every render 3 dB low; found in the T-047 review); saved projects keep their stored master volume. Correct the comments that attribute the -3 dB to the pan law (tests/goldens/README.md, tests/unit/AudioImportTests.cpp, tests/unit/AudioClipPropertiesTests.cpp) and update affected goldens (incl. the T-040 VST3 goldens).
- Acceptance:
  - [x] AC1: Master volume -6 dB lowers the full-mix peak by 6.0 ± 0.1 dB (Catch2 on render)
  - [x] AC2: `VibeTestGain` on the master at -12 dB lowers the render by 12.0 ± 0.1 dB (Catch2 on render)
  - [x] AC3: Master changes are undoable; the master cannot be deleted or moved (`invalid_params`) (Catch2)
  - [x] AC4: In a new project, a 0 dBFS sine on a track at 0 dB, pan 0 renders at 0.0 ± 0.1 dBFS peak, and `project.get` reports master volume 0 dB (Catch2 on render)

### T-050: Level metering
- Status: done
- Depends: T-047, T-016, T-090
- Attempts: 0/3
- Milestone: M2
- Description: Per-track, return and master peak/RMS meters measured on the audio thread with atomics only (no locks/allocation), read by query `mixer.getMeters` and pushed to clients as a `mixer.meters` notification at ~20 Hz while playing.
- Acceptance:
  - [x] AC1: During headless playback of a synth clip, the playing track's meter peak is > -30 dBFS and a silent track reads -inf/below -100 dBFS (integration test with timing tolerance)
  - [x] AC2: Notifications arrive at 15–30 Hz while playing and stop within 500 ms after stop (integration test)
  - [x] AC3: Meter code on the audio thread has no locks or allocations (reviewer check)

### T-051: Playback performance benchmark
- Status: done
- Depends: T-046, T-047, T-090
- Attempts: 0/3
- Milestone: M2
- Description: PRD §8 target "16 tracks, a few plugins, no dropouts" (assumption pending PM Q1). Benchmark: 16 MIDI tracks each with the built-in synth + EQ + compressor, 2 returns with reverb/delay; measures offline render speed and runs 30 s of real-time playback on the T-090 null device counting overruns. Built with the `linux-release` preset (debug timings are meaningless). Runs only on a weekly schedule and `workflow_dispatch` (ADR-014 Actions minutes), never on push/PR. Thresholds per ADR-021, tunable after Q1.
- Acceptance:
  - [x] AC1: Offline render of 30 s of the benchmark project, `linux-release` build, finishes ≥ 4× faster than real time on the Linux CI runner (CTest benchmark output from a `workflow_dispatch` run)
  - [x] AC2: 30 s real-time headless playback, `linux-release` build, reports 0 audio-callback overruns (CTest output from a `workflow_dispatch` run)
  - [x] AC3: The benchmark is a separate workflow triggered only by `schedule` and `workflow_dispatch`, not by push/PR, and does not block merges (workflow file inspection + run URL)

### T-052: Browser sidebar UI
- Status: done
- Depends: T-026, T-039, T-040
- Attempts: 0/3
- Milestone: M2
- Description: Left sidebar with categories Instruments, Audio Effects, Plugins (from `plugins.list`), search field and "Rescan plugins" action; double-click adds the item to the selected track, drag-and-drop onto a track or device chain adds it there.
- Acceptance:
  - [x] AC1: Searching "gain" shows `VibeTestGain` and hides non-matching items (Playwright)
  - [x] AC2: Dragging the built-in synth onto a MIDI track results in the device in `project.get` (Playwright)
  - [x] AC3: Screenshot attached to the report (reviewer check)

### T-053: Device chain view UI
- Status: done
- Depends: T-052, T-030
- Attempts: 0/3
- Milestone: M2
- Description: Detail panel tab showing the selected track's devices left-to-right (Ableton device view): bypass toggle, delete, drag to reorder, collapsed/expanded state.
- Acceptance:
  - [x] AC1: Bypass, delete and reorder each produce the expected `project.get` device list (Playwright, one test per action)
  - [x] AC2: A device added via RPC appears in the chain within 500 ms (Playwright)

### T-054: Device parameter controls UI
- Status: done
- Depends: T-053, T-042, T-044
- Attempts: 0/3
- Milestone: M2
- Description: Generic controls for every device parameter (knob/slider with display text, double-click to reset), preset dropdown from `device.listPresets`, "Edit" button calling `device.openEditor` when supported (hidden in browser mode on `not_supported`).
- Acceptance:
  - [x] AC1: Dragging the `gainDb` control of `VibeTestGain` changes the value in `device.getParameter` and the displayed text matches the engine's display text (Playwright)
  - [x] AC2: Choosing a preset calls `device.loadPreset` and the controls update (Playwright)
  - [x] AC3: A parameter changed via RPC updates the control within 500 ms (Playwright)

### T-055: Track mixer controls UI
- Status: done
- Depends: T-029, T-047, T-050
- Attempts: 0/3
- Milestone: M2
- Description: Arrangement track header mixer section: volume slider (dB readout), pan knob, mute and solo buttons, level meter fed by `mixer.meters`.
- Acceptance:
  - [x] AC1: Each control produces the expected `project.get` mixer value (Playwright, one test per control)
  - [x] AC2: During playback the meter of a playing track is visibly above its idle height (Playwright pixel/height check + screenshot)

### T-056: Mixer view UI (returns, sends, master)
- Status: done
- Depends: T-055, T-048, T-049
- Attempts: 0/3
- Milestone: M2
- Description: Mixer section/view with return tracks and master: send level knobs per track per return, "Add return track", master volume and meter, return and master device chains reachable in the detail panel.
- Acceptance:
  - [x] AC1: Adding a return and turning a send knob produce the expected `project.get` sends (Playwright)
  - [x] AC2: Master volume control changes the master volume in `project.get` (Playwright)
  - [x] AC3: Screenshot attached to the report (reviewer check)

### T-057: MCP integration scenario for M2
- Status: done
- Depends: T-010, T-042, T-045, T-046, T-048, T-049, T-089
- Attempts: 0/3
- Milestone: M2
- Description: Vitest scripted MCP session building a small mix: synth and sampler tracks, EQ/compressor on tracks, a reverb return with sends, master volume, parameter changes, preset load; checks project state and render.
- Acceptance:
  - [x] AC1: The resulting `project.get` matches a stored fixture (ids normalized) (Vitest)
  - [x] AC2: `project.render` (T-089) via MCP writes a WAV whose peak/RMS match the fixture within 0.1 dB (Vitest)
  - [x] AC3: `plugins.list` via MCP includes built-ins and the scanned test plugins (Vitest)

### T-058: Real-AI scenario M2
- Status: done
- Depends: T-057, T-037
- Attempts: 0/3
- Milestone: M2
- Description: Scenario using the T-037 harness: on a prepared project with drums, bass and chords, "make the chords sit behind the drums: lower them, pan them slightly left, add a reverb return with a send from the chords and an EQ cutting their low end".
- Acceptance:
  - [x] AC1: Checker asserts chord volume below its initial value, pan in [-0.5, -0.05], a return with a reverb device and a send > -inf dB from the chord track, an EQ on the chord track with a low-cut/low-shelf reduction (tester runs the scenario; transcript excerpt + checker output in report)
  - [x] AC2: Checker fails on the unchanged prepared project (unit test of the checker)

### T-099: "Connect AI" instructions dialog
- Status: done
- Depends: T-036, T-026
- Attempts: 0/3
- Milestone: M2
- Description: PM request 2026-12-20 (Q11): a small "Connect AI" button in the UI opens a dialog with short instructions for connecting the Vibe DAW MCP server to popular agents: Claude Desktop, Claude Code, ChatGPT via OpenAI Codex (PM decision Q11: Codex uses the ChatGPT subscription and supports local stdio MCP; ChatGPT chat itself needs a remote MCP and stays post-MVP) and a ready-to-copy MCP JSON config (`mcpServers`). The commands and JSON use the real values of the running app: engine WebSocket URL (actual port) and the absolute path of the MCP server, exposed by a new read-only command (e.g. `app.getMcpInfo`) so agents and tests see the same data. Prerequisite stated in the dialog until the MCP server is bundled: Node.js 22. Not the full "connect to AI" wizard (PRD §5, still post-MVP).
- Acceptance:
  - [x] AC1: The button opens the dialog with a section per agent and the JSON section, and Escape closes it (Playwright)
  - [x] AC2: The JSON is valid, has `mcpServers.vibe-daw` whose command/args/env match the command's MCP server path and engine URL, and the copy button puts it on the clipboard (Playwright)
  - [x] AC3: Starting the MCP server exactly as the generated JSON says, against a headless engine, lists the tools over MCP (Vitest)
  - [x] AC4: Screenshot attached to the report (reviewer check)

### T-100: Bundle the MCP server with the desktop app builds
- Status: done
- Depends: T-099
- Attempts: 0/3
- Milestone: M2
- Description: Follow-up of the T-099 review. The Windows and macOS desktop artifacts (CI `VibeDAW-*` uploads) contain no MCP server, so the "Connect AI" dialog shows the not-found hint in the PM's test build. Build `mcp-server` in those jobs as a self-contained bundle (no `node_modules` needed at runtime, e.g. esbuild) and place it where `app.getMcpInfo` finds it (next to the exe on Windows; inside the .app, e.g. `Contents/Resources`, on macOS, extending the lookup). Node.js stays a user prerequisite.
- Acceptance:
  - [x] AC1: The bundled `main.js` runs with plain `node` outside the repo (copied to a temp folder without `node_modules`) and lists the tools against a headless engine (CI step or Vitest)
  - [x] AC2: A smoke test of the packaged desktop app on Windows CI reports `app.getMcpInfo.mcpServerPath` pointing inside the artifact layout (Actions run URL)
  - [x] AC3: The uploaded Windows artifact contains the bundle at the expected path (Actions artifact listing in the report)

### T-101: Live audible feedback while dragging level controls
- Status: done
- Depends: T-055, T-054, T-056
- Attempts: 0/3
- Milestone: M2
- Description: PM feedback 2026-12-20 (manual test of the Windows build): dragging track volume, clip gain, clip fades (and other drag controls) changes the sound only when the mouse is released; it must change continuously with the cursor while playing. Today every drag sends one command on release (T-055 track mixer ADR, ADR-050 clip gestures, ADR-080 device sliders: "one undo step per gesture"). Keep one undo step per gesture but apply values live: add an engine-side gesture mechanism usable by UI and MCP (e.g. an optional `gesture {id, phase: begin|update|end}` on the affected commands, or begin/update/end commands, where updates apply immediately without new undo steps and `end` leaves exactly one undo step from the gesture start value; an abandoned gesture is closed on timeout/disconnect). Cover every continuous drag control: track volume and pan (header and mixer view), send levels, master volume, return volume/pan, device parameter sliders, clip gain, clip fade in/out. Updates rate-limited in the UI (e.g. ≤ 30/s, latest value wins).
- Acceptance:
  - [x] AC1: While the transport plays, a drag gesture on the track volume slider changes the measured track output level before the mouse is released (Playwright against a real engine reading `mixer.getMeters` or engine state mid-drag)
  - [x] AC2: Same for clip gain, clip fade-in, a send level and a device parameter slider: the engine value changes before release (Playwright)
  - [x] AC3: Each completed gesture leaves exactly one undo step whose undo restores the value from before the gesture; a gesture abandoned without `end` (client disconnect) is closed and leaves at most one undo step (Catch2)
  - [x] AC4: Every continuous drag control in the UI uses the live gesture path; listed in the report with its test (code inspection + tests)

### T-102: Live audible breakpoint drags in automation lanes
- Status: done
- Depends: T-078, T-101
- Attempts: 0/3
- Milestone: M4
- Description: Follow-up of the T-078 review (#3) in the spirit of the PM feedback that led to T-101: dragging an automation breakpoint during playback is heard only on release. Extend the ADR-087 gesture mechanism to `automation.setPoints` (live updates without undo steps, exactly one undo step per gesture, closed on disconnect/idle) and use it in the automation lane drags (move and add-while-pressed).
- Acceptance:
  - [x] AC1: While the transport plays, dragging a volume breakpoint changes the engine's automation points (`automation.get`) and the measured level before the mouse is released (Playwright against a real engine)
  - [x] AC2: A completed breakpoint drag leaves exactly one undo step restoring the pre-gesture points; an abandoned gesture is closed with at most one step (Catch2)

## M3 — Ears (audio analysis)

### T-059: Analysis render targets
- Status: done
- Depends: T-006, T-048, T-049
- Attempts: 0/3
- Milestone: M3
- Description: Internal analysis API rendering a time range (beats) of: one track (its clips, devices and fader, excluding sends and the master chain), a set of tracks (sum of those), or the master (full mix with returns and master chain) into an in-memory buffer or temp WAV. Does not change project state or undo history.
- Acceptance:
  - [x] AC1: Two tracks with different notes: rendering track A alone matches the golden of A even when B is soloed in the project (golden test)
  - [x] AC2: Rendering the set {A, B} equals the sample-wise sum of A and B within 1e-5 (Catch2)
  - [x] AC3: Rendering the master with a `VibeTestGain` at -6 dB on the master is 6 dB below the set {A, B} (Catch2)
  - [x] AC4: `project.get` and the undo history are unchanged after any analysis render (Catch2)

### T-060: Loudness and level statistics
- Status: done
- Depends: T-002
- Attempts: 0/3
- Milestone: M3
- Description: Pure DSP module on audio buffers: integrated LUFS (ITU-R BS.1770-4 with gating), max short-term and momentary LUFS, loudness range, sample peak and true peak (≥ 4× oversampling) in dBFS, RMS per channel, crest factor, clipped-sample count, stereo correlation.
- Acceptance:
  - [x] AC1: A 20 s 1 kHz stereo sine at -23 dBFS per channel (EBU Tech 3341 test 1) measures -23.0 ± 0.1 LUFS integrated (Catch2)
  - [x] AC2: An amplitude-1.0 sine at fs/4 with 45° phase has sample peak -3.01 ± 0.05 dBFS and true peak 0.0 ± 0.5 dBTP (Catch2)
  - [x] AC3: RMS of a full-scale sine is -3.01 ± 0.01 dBFS, silence returns -inf/floor value without NaN (Catch2)
  - [x] AC4: Correlation is +1 for identical channels and -1 for inverted channels (±0.01) (Catch2)

### T-061: Spectral band analysis
- Status: done
- Depends: T-002
- Attempts: 0/3
- Milestone: M3
- Description: FFT-based (juce::dsp::FFT) average spectrum (FFT size 8192 at any sample rate up to 48 kHz, 16384 above; Hann window, 50 % overlap, power averaged over frames) and energy per band, where each bin's power is split between bands in proportion to the overlap of the bin's frequency interval [f − Δf/2, f + Δf/2] with the band (fractional bin weighting): sub 20–60, bass 60–250, low-mid 250–500, mid 500–2k, upper-mid 2k–4k, presence 4k–6k, air 6k–20k Hz (dB relative to total), spectral centroid and rolloff.
- Acceptance:
  - [x] AC1: A 100 Hz sine puts ≥ 99 % of energy in the bass band (Catch2)
  - [x] AC2: 10 s of seeded white noise at 48 kHz (FFT size 8192, Δf ≈ 5.9 Hz) gives band energies proportional to bandwidth within ±1 dB, including the 40 Hz-wide sub band (Catch2)
  - [x] AC3: Spectral centroid of a 1 kHz sine is 1000 ± 20 Hz (Catch2)

### T-062: Spectrogram PNG
- Status: done
- Depends: T-002
- Attempts: 0/3
- Milestone: M3
- Description: STFT spectrogram rendered to PNG (default 1024×512) with a log-frequency axis (20 Hz–20 kHz), dB color map, time and frequency labels; works headless (software rendering, no display).
- Acceptance:
  - [x] AC1: For a 2 s log sweep 100 Hz→10 kHz, the brightest row in each column follows the expected frequency (±1/6 octave) (Catch2 on decoded PNG pixels)
  - [x] AC2: Output is deterministic: two runs produce byte-identical PNGs on the same platform (Catch2)
  - [x] AC3: Generated on Linux CI without a display (CI log) and the sample image is attached to the report (reviewer check)

### T-063: `analysis.analyze` command
- Status: done
- Depends: T-059, T-060, T-061, T-062
- Attempts: 0/3
- Milestone: M3
- Description: Command `analysis.analyze {target: master | tracks [ids], range?, spectrogram?: {width, height}}` returning loudness/level stats, band energies and the spectrogram (path of a PNG in the engine temp folder, plus base64 when requested). `mutates: false` (writing only into the engine-owned temp folder does not count as writing files under the ADR-021 `mutates` rule), not undoable, `mcp: true`. Range defaults to the whole song. Note (ADR-061): `measureLevels` treats the outside of the buffer as silence, so for a range analysis render some context around the range or ignore the edges for true peak.
- Acceptance:
  - [x] AC1: Result fields validate against the schema and match the T-060/T-061 values for the same render (Catch2)
  - [x] AC2: Analysing a 4-bar project with 2 tracks finishes within 10 s on CI Linux (Catch2 timing)
  - [x] AC3: Unknown track id returns `invalid_params`; an empty range returns `invalid_params` (Catch2)
  - [x] AC4: Available via RPC; `project.changed` is not sent (integration test)

### T-064: Text description of analysis results
- Status: done
- Depends: T-063
- Attempts: 0/3
- Milestone: M3
- Description: Deterministic rule-based English text (2–5 sentences) generated from stats and bands, e.g. loudness class, clipping, dominant/weak bands, dynamics (crest factor), stereo width, silence; included as `description` in `analysis.analyze`. Thresholds documented in code and the schema description.
- Acceptance:
  - [x] AC1: Fixture stats map to expected phrases: clipping > 0 → mentions clipping; integrated > -9 LUFS → "very loud"; bass band ≥ 6 dB above mid → "bass-heavy"; silence → "silent" (Catch2 table test)
  - [x] AC2: Same input always gives the same text (Catch2)
  - [x] AC3: Description of every fixture is ≤ 600 characters (Catch2)

### T-065: Plugin and preset audition
- Status: done
- Depends: T-063, T-064, T-042, T-045, T-046
- Attempts: 0/3
- Milestone: M3
- Description: Command `analysis.audition {pluginId, presetId?, parameters?, phrase?}`: instruments play a built-in reference MIDI phrase (bass note, chord, short melody over 2 bars at 120 BPM) or given notes; effects process a built-in reference signal (drum-like transients + pink noise + sine chord). Rendered in a temporary edit that never touches the open project; returns `analysis.analyze`-style results. `mutates: false`.
- Acceptance:
  - [x] AC1: Auditioning `VibeTestSynth` returns non-silent stats and its spectrum has its strongest band where the phrase's fundamentals are (Catch2)
  - [x] AC2: Auditioning `VibeTestGain` at -12 dB returns integrated loudness 12 ± 0.2 LU below the reference signal's (Catch2)
  - [x] AC3: Two presets of `VibeTestSynth` give different descriptions/stats (Catch2)
  - [x] AC4: `project.get` and undo history are unchanged after audition (Catch2)

### T-066: MCP image content for analysis
- Status: done
- Depends: T-010, T-063, T-065
- Attempts: 0/3
- Milestone: M3
- Description: MCP tools for `analysis.analyze` and `analysis.audition` return the text description and stats as text content and the spectrogram as MCP `image` content (`image/png`, base64), with a size cap documented in the tool description.
- Acceptance:
  - [x] AC1: Tool result contains one `image` item with mimeType `image/png` whose decoded bytes start with the PNG signature, and one text item with the description (Vitest)
  - [x] AC2: `spectrogram: false` returns no image item (Vitest)
  - [x] AC3: The image is ≤ 1 MB for the default size (Vitest)

### T-067: MCP integration scenario for M3
- Status: done
- Depends: T-066, T-064
- Attempts: 0/3
- Milestone: M3
- Description: Vitest scripted MCP session on a prepared project (bass-heavy track, quiet hi-hat track, clipping master) analysing each track, a set of tracks and the master, and auditioning a built-in synth preset.
- Acceptance:
  - [x] AC1: The bass track's result has the bass band dominant, the hi-hat track's the presence/air bands (Vitest)
  - [x] AC2: The master result reports clipping and the description mentions it (Vitest)
  - [x] AC3: Every analysis tool response arrives within 15 s (Vitest timing)

### T-068: Real-AI scenario M3
- Status: done
- Depends: T-067, T-037
- Attempts: 0/3
- Milestone: M3
- Description: Scenario: on a prepared project where one of four tracks is 10 dB too loud and muddy (boosted 200–400 Hz), ask "listen to the mix and fix the most obvious problem" with the analysis tools available.
- Acceptance:
  - [x] AC1: The transcript shows the agent called an analysis tool, and the checker asserts the offending track's level was reduced by ≥ 4 dB or its low-mid band energy by ≥ 3 dB in a re-analysis (tester runs the scenario; transcript excerpt + checker output in report)
  - [x] AC2: Checker fails on the unchanged prepared project (unit test of the checker)

## M4 — Recording, automation, versioning, export

### T-069: Test audio and MIDI input devices
- Status: done
- Depends: T-016
- Attempts: 1/3
- Milestone: M4
- Description: For headless tests: a file-backed audio device type (input plays a given WAV, output discarded) and a virtual MIDI input whose events can be injected by tests with sample-accurate timestamps; enabled only by an engine flag (`--test-devices`), never in release UI.
- Acceptance:
  - [x] AC1: With `--test-devices`, the engine lists the test audio input and virtual MIDI input (integration test)
  - [x] AC2: Without the flag, neither device exists (integration test)
  - [x] AC3: The audio input delivers the WAV samples unchanged to an input monitor tap (Catch2)

### T-070: Audio and MIDI device settings commands
- Status: done
- Depends: T-069, T-091
- Attempts: 0/3
- Milestone: M4
- Description: Commands `audio.getDevices` (types, inputs, outputs, sample rates, buffer sizes, current), `audio.setDevice`, `midi.listInputs`, `midi.setInputEnabled`. Stored in engine settings (not the project), not undoable, `mcp: true`. `audio.setDevice` and `midi.setInputEnabled` are `mutates: true` (they change settings/devices, ADR-021 `mutates` rule); `audio.getDevices` and `midi.listInputs` are `mutates: false`.
- Acceptance:
  - [x] AC1: Selecting the test device with 48 kHz / 256 samples is reported back by `audio.getDevices` (integration test)
  - [x] AC2: Settings persist across an engine restart with the same settings folder (integration test)
  - [x] AC3: An unsupported sample rate returns `invalid_params` and keeps the previous device (integration test)

### T-071: Track inputs, arm and monitoring
- Status: done
- Depends: T-070, T-009, T-090
- Attempts: 0/3
- Milestone: M4
- Description: Commands `track.setInput` (audio input channel(s) for audio tracks, MIDI input or "all" for MIDI tracks), `track.setArmed`, `track.setMonitor` (auto/in/off). Shown in `project.get`; input/monitor undoable, arm not undoable. All three are `mutates: true` (arming prepares recording, ADR-021 `mutates` rule).
- Acceptance:
  - [x] AC1: Each command changes `project.get` as specified (Catch2, one test per command)
  - [x] AC2: With monitor `in`, the test audio input is audible in the track's meter while stopped (integration test)

### T-072: Metronome and count-in
- Status: done
- Depends: T-016, T-089, T-090
- Attempts: 0/3
- Milestone: M4
- Description: Command `transport.setMetronome {enabled, countInBars 0|1|2, levelDb}`; click on the beat with accent on the downbeat during playback and recording; never included in offline renders (`project.render`, export, analysis). `transport.setMetronome` is `mutates: true` (ADR-021 `mutates` rule).
- Acceptance:
  - [x] AC1: Real-time headless playback with metronome on produces clicks at beat times ±1 ms on the master tap (integration test)
  - [x] AC2: `project.render` (T-089) with metronome on is sample-identical to metronome off (Catch2)
  - [x] AC3: Settings appear in `transport.get` (Catch2)

### T-073: Audio recording
- Status: done
- Depends: T-071, T-021, T-072
- Attempts: 0/3
- Milestone: M4
- Description: Command `transport.record` (start at the current position, after the T-072 count-in if enabled; `mutates: true`, ADR-021 `mutates` rule) and `transport.stop` finishing the take: armed audio tracks get a new audio clip whose file is stored in the project's `audio/` folder; recording latency compensated. Undo removes the recorded clips. Recording progress for clients: `transport.get` gains `recording {active, startBeat, currentBeat, trackIds}` and the engine sends a `transport.recordingProgress` notification at ≥ 10 Hz while recording (in-progress take ranges per track; T-074 adds MIDI notes recorded so far), so the UI can draw growing clips without new commands.
- Acceptance:
  - [x] AC1: Recording 2 s from the test audio device yields a clip whose audio has correlation ≥ 0.99 with the source after alignment and start error ≤ 1 ms (integration test)
  - [x] AC2: Two armed audio tracks record in one take into two clips (integration test)
  - [x] AC3: The take survives save/open and is undoable as one step (integration test)
  - [x] AC4: During a 2 s recording, `transport.recordingProgress` notifications arrive at ≥ 10 Hz with monotonically increasing `currentBeat`, `transport.get.recording.active` is true, and both stop within 500 ms after `transport.stop` (integration test)

### T-074: MIDI recording
- Status: done
- Depends: T-071, T-073, T-015
- Attempts: 0/3
- Milestone: M4
- Description: During `transport.record`, armed MIDI tracks record notes from their MIDI input into a new MIDI clip (overdub into an existing clip not required); undo removes the take. `transport.recordingProgress` (T-073) also carries the notes recorded so far per armed MIDI track.
- Acceptance:
  - [x] AC1: Injected notes (pitch, velocity, start, length) appear in `notes.list` with timing error ≤ 2 ms at 120 BPM (integration test)
  - [x] AC2: A note still held at stop ends at the stop position (integration test)
  - [x] AC3: The take is undoable as one step (integration test)
  - [x] AC4: An injected note appears in a `transport.recordingProgress` notification within 200 ms while recording (integration test)

### T-075: Recording UI
- Status: done
- Depends: T-073, T-074, T-072, T-032, T-029
- Attempts: 0/3
- Milestone: M4
- Description: Arm button and input/monitor selectors in track headers, record button (F9) in the transport bar, metronome and count-in toggles, recording clips drawn as they grow from `transport.recordingProgress` notifications (T-073/T-074).
- Acceptance:
  - [x] AC1: Arm + record + stop through the UI with test devices creates a clip on the armed track (Playwright with `--test-devices`)
  - [x] AC2: Metronome toggle changes `transport.get` (Playwright)
  - [x] AC3: Screenshot during recording attached to the report (reviewer check)

### T-076: Audio settings UI
- Status: done
- Depends: T-070, T-026
- Attempts: 0/3
- Milestone: M4
- Description: Preferences dialog: audio device type, input/output devices, sample rate, buffer size (latency shown), MIDI inputs enable/disable.
- Acceptance:
  - [x] AC1: Changing the buffer size in the dialog is reported by `audio.getDevices` (Playwright with `--test-devices`)
  - [x] AC2: Enabling the virtual MIDI input updates `midi.listInputs` (Playwright)

### T-077: Automation commands
- Status: done
- Depends: T-041, T-047, T-048, T-049
- Attempts: 0/3
- Milestone: M4
- Description: Commands `automation.listTargets {trackId}` (volume, pan, send levels, device parameters), `automation.setPoints {trackId, target, points [{beat, value, curve}]}` (replaces points in the given range), `automation.removePoints`, `automation.get`, `automation.setEnabled` (Ableton "re-enable automation"). Undoable. Automation appears in `project.get` per track.
- Acceptance:
  - [x] AC1: Volume automation from -inf to 0 dB over one bar renders levels within ±0.5 dB of the expected curve at 4 checkpoints (Catch2 on render)
  - [x] AC2: Automating `VibeTestGain.gainDb` changes the render as expected (golden test)
  - [x] AC3: Each command is undoable; automation survives save/open (Catch2)

### T-078: Automation UI
- Status: done
- Depends: T-077, T-027
- Attempts: 0/3
- Milestone: M4
- Description: Automation lanes under tracks (toggle with A), target chooser, breakpoint drawing (click adds, drag moves, double-click deletes), line drawn between points, re-enable automation button.
- Acceptance:
  - [x] AC1: Adding, moving and deleting a breakpoint produce the expected `automation.get` points (Playwright, one test per gesture)
  - [x] AC2: Automation added via RPC appears within 500 ms (Playwright)
  - [x] AC3: Screenshot attached to the report (reviewer check)

### T-079: Project versions: save, list, switch
- Status: done
- Depends: T-008, T-021
- Attempts: 0/3
- Milestone: M4
- Description: ARCHITECTURE §6. Commands `version.save {name, note?}`, `version.list`, `version.switch {id}` storing Edit snapshots in the project folder's `versions/` with metadata (id, name, note, timestamp, parent); audio is referenced, never copied. Switching first saves unsaved changes as an automatic version so no work is lost. Not undoable (the switch clears undo history), `mcp: true`. `version.save` and `version.switch` are `mutates: true` (they write files and change the project, ADR-021 `mutates` rule); `version.list` is `mutates: false`. Requires a saved project (`no_path` otherwise).
- Acceptance:
  - [x] AC1: Save v1, change tempo, save v2, switch to v1: `project.get` equals the v1 state (Catch2)
  - [x] AC2: Ten versions of a project with a 10 MB audio file increase the folder size by < 1 MB (Catch2)
  - [x] AC3: Switching with unsaved changes creates an automatic version containing them (Catch2)
  - [x] AC4: Versions survive closing and reopening the project (Catch2)

### T-080: A/B comparison
- Status: done
- Depends: T-079, T-016, T-090
- Attempts: 0/3
- Milestone: M4
- Description: Commands `version.setAB {a, b}` and `version.toggleAB` switching between two versions quickly, keeping transport position and play state; `transport.get`/`project.get` report which slot is active. Both are `mutates: true` (ADR-021 `mutates` rule).
- Acceptance:
  - [x] AC1: Toggling during headless playback swaps `project.get` to the other version and playback continues from the same position ±50 ms (integration test)
  - [x] AC2: A toggle on a 16-track project completes in < 500 ms on CI Linux (Catch2 timing)
  - [x] AC3: Toggling never loses unsaved edits (they are saved as an automatic version first) (Catch2)

### T-081: Version diff summary
- Status: done
- Depends: T-079
- Attempts: 0/3
- Milestone: M4
- Description: Command `version.diff {from, to}` (`mutates: false`) returning structured changes (tracks added/removed/renamed, clips added/removed/moved, note count changes per clip, devices and parameters changed, mixer and automation changes, tempo) and a short English text summary.
- Acceptance:
  - [x] AC1: For a fixture pair (one track added, tempo 120→100, a clip moved, a volume change) every change is listed and nothing else (Catch2)
  - [x] AC2: Diff of a version with itself is empty with summary "No changes" (Catch2)

### T-082: Versioning UI
- Status: done
- Depends: T-080, T-081, T-026, T-032
- Attempts: 0/3
- Milestone: M4
- Description: Versions panel for non-AI users: save version (name, note), list with timestamps, switch, pick A and B and an A/B toggle button in the transport bar, diff summary view between two versions.
- Acceptance:
  - [x] AC1: Saving and switching versions through the panel produce the expected `version.list` and `project.get` (Playwright)
  - [x] AC2: The A/B button toggles the active slot and shows which one is active (Playwright)
  - [x] AC3: Diff view shows the `version.diff` summary text (Playwright + screenshot)

### T-083: WAV export
- Status: done
- Depends: T-006, T-049, T-016, T-089
- Attempts: 0/3
- Milestone: M4
- Description: Command `export.audio {path, format: "wav", sampleRate 44100|48000, bitDepth 16|24|32f, range: song|loop|{start,end}, normalize?, dither?}` rendering the master; builds on `project.render` (T-089), adding format options, normalize and dither. Song range = start to end of the last clip plus effect tail (documented); `loop` uses the T-016 loop range. Not undoable, `mutates: true` (writes a file at a caller-chosen path, ADR-021 `mutates` rule).
- Acceptance:
  - [x] AC1: Exported 24-bit WAV has the expected header (rate, bit depth, channels) and matches the offline render within 1 LSB (Catch2)
  - [x] AC2: Range `loop` exports exactly the loop length ±1 sample (Catch2)
  - [x] AC3: Normalize produces a sample peak of -0.1 dBFS ± 0.05 dB (Catch2)
  - [x] AC4: An invalid path or existing directory returns a structured error (Catch2)

### T-084: MP3 export
- Status: done
- Depends: T-083, T-092
- Attempts: 0/3
- Milestone: M4
- Description: `export.audio` gains `format: "mp3"` with CBR 128/192/320 kbps and title/artist ID3 tags, using the libmp3lame shared library built by T-092 (LGPL-2.0-or-later, GPLv3-compatible; ARCHITECTURE §4).
- Acceptance:
  - [x] AC1: Exported MP3 decodes (JUCE MP3 reader or ffmpeg in the test) to the same duration ±1 frame and correlation ≥ 0.95 with the WAV export (Catch2)
  - [x] AC2: The file header reports the requested bitrate and contains the ID3 title (Catch2)
  - [x] AC3: MP3 export tests pass on Linux and Windows CI using the T-092 library (Actions run URL)

### T-085: Export UI
- Status: done
- Depends: T-083, T-084, T-034
- Attempts: 0/3
- Milestone: M4
- Description: File > Export Audio dialog: format (WAV/MP3), sample rate, bit depth or bitrate, range, normalize, path (native save dialog through the T-035 bridge when available); progress and result message.
- Acceptance:
  - [x] AC1: Exporting through the dialog creates a WAV and an MP3 with the chosen settings (Playwright + file inspection in the test)
  - [x] AC2: An export error is shown to the user (Playwright)

### T-086: Autosave and crash recovery
- Status: done
- Depends: T-008, T-079
- Attempts: 0/3
- Milestone: M4
- Description: PRD §8 "project saves automatically and work is not lost after a plugin crash" (confirmed by the PM, Q1/Q3, ADR-034). Proposed: periodic autosave (default every 2 min and after N commands) to a recovery file in the project folder (or temp for unsaved projects); on startup offer recovery. Plugin crash isolation (out-of-process plugins) is post-MVP (PM Q3, ADR-034); in the MVP, autosave plus out-of-process plugin scanning (T-039) cover plugin crashes.
- Acceptance:
  - [x] AC1: After killing the engine process (SIGKILL) 2 min + 5 s after the last edit, restarting offers recovery and restores `project.get` (integration test)
  - [x] AC2: Autosave never overwrites the user's saved Edit file (Catch2)
  - [x] AC3: Autosave interval is configurable and autosave can be turned off through a settings command that is `mutates: true` (ADR-021 `mutates` rule) (Catch2)

### T-087: MCP integration scenario for M4
- Status: done
- Depends: T-010, T-073, T-074, T-077, T-080, T-081, T-084
- Attempts: 0/3
- Milestone: M4
- Description: Vitest scripted MCP session: record MIDI and audio with test devices, add volume and parameter automation, save versions, A/B toggle, diff, export WAV and MP3.
- Acceptance:
  - [x] AC1: Final `project.get`, `version.list` and `version.diff` match stored fixtures (ids and timestamps normalized) (Vitest)
  - [x] AC2: Both exported files exist, decode and have the expected duration ±1 frame (Vitest)

### T-088: Real-AI scenario M4
- Status: done
- Depends: T-087, T-037
- Attempts: 0/3
- Milestone: M4
- Description: Scenario: "save the current state as version 'before', make the chorus louder with an automation rise over the last 2 bars, save as 'after', compare both versions and export the 'after' version as MP3 320 kbps".
- Acceptance:
  - [x] AC1: Checker asserts versions 'before' and 'after' exist, 'after' has rising volume automation in the last 2 bars, `version.diff` lists the automation change, and an MP3 at 320 kbps exists at the requested path (tester runs the scenario; transcript excerpt + checker output in report)
  - [x] AC2: Checker fails on a project without the 'after' version (unit test of the checker)

### T-092: LAME (libmp3lame) build as a separate shared library
- Status: done
- Depends: T-003
- Attempts: 0/3
- Milestone: M4
- Description: LAME has no CMake build. Add `third_party/lame/` with a CMake build of libmp3lame from a pinned upstream release tarball (version and SHA-256 pinned, fetched with CPM/`FetchContent`, not committed), producing a shared library (`.so` / `.dll` / `.dylib`) on Linux, Windows (MSVC) and macOS that the engine links dynamically. LGPL-2.0-or-later compliance: the library stays a separate, replaceable shared object; the LAME license text and a pointer to the exact source are shipped next to the binary (`licenses/`); compliance is documented in `docs/THIRD_PARTY.md`. No encoder features beyond what T-084 needs.
- Acceptance:
  - [x] AC1: `cmake --build` produces the libmp3lame shared library on Linux (command output) and on Windows and macOS CI (Actions run URL)
  - [x] AC2: A Catch2 test encodes 1 s of a 440 Hz sine at 192 kbps through the library API and the result decodes (JUCE MP3 reader) to 1 s ± 1 frame (Catch2)
  - [x] AC3: The engine binary links the library dynamically (`ldd`/`dumpbin /dependents` output) and the build output contains the LAME license text (command output)
  - [x] AC4: The source URL, version and SHA-256 are pinned and `docs/THIRD_PARTY.md` describes the LGPL compliance (file inspection)

### T-103: Restore the macOS CI test job
- Status: done
- Depends: T-003
- Attempts: 0/3
- Milestone: M4
- Description: macOS CI runs only on manual dispatch and PRs to main (ADR-014), so regressions piled up unseen since 2026-12-19 (last green macOS run 50427553980). After the charconv build fix, run 50800714341 builds but 58 of 553 tests abort (SIGABRT) on macOS, all hosting the VST3 test plugins (e.g. `VibeTestGain.vst3` in TestPluginTests, MasterChannelTests, DevicePresetTests, AutomationTests) plus the T-016 PlaybackController test. Find the root cause and fix it in product or build code (never skip or weaken tests). Iterate on macOS through CI on a scratch branch.
- Acceptance:
  - [x] AC1: "Build and test (macos)" passes on a CI run of develop (Actions run URL)
  - [x] AC2: Linux and Windows CI jobs stay green on the same commit (Actions run URL)

### T-104: A/B toggle must not hold back the playhead while the other version loads
- Status: done
- Depends: T-080
- Attempts: 0/3
- Milestone: M4
- Description: Windows CI (runs 50842395725, 50842444823 on 272aba4) fails "T-080 AC1 toggling during headless playback … within 50 ms" intermittently: when a toggle takes ~55 ms the playhead resumes from where it was before the toggle, so the discontinuity equals the load time (-54 ms). The position after a toggle should be where playback would be had it not stopped (old position + elapsed time, wrapped by the loop), so the discontinuity no longer grows with load time. Never loosen the T-080 bound.
- Acceptance:
  - [x] AC1: A Catch2 test with an artificially slowed version load (≥ 200 ms, test hook) still meets the T-080 AC1 bound (≤ 50 ms discontinuity) (Catch2)
  - [x] AC2: T-080 AC1 passes 20 repeated runs on Linux and passes on Windows CI (command output, Actions run URL)

### T-105: "Connect AI": one-off temporary Claude Code session command
- Status: done
- Depends: T-099
- Attempts: 1/3
- Milestone: M4
- Description: PM request 2026-12-21: in the "Connect AI" dialog add an option with a ready-to-copy command (PowerShell on Windows, POSIX shell on macOS/Linux) that starts one temporary Claude Code session with the Vibe DAW MCP server loaded for that session only (e.g. `claude --mcp-config <inline JSON>`), so the user can prompt right away and nothing is added to their permanent MCP list; closing the terminal leaves no trace. Use the real values from `app.getMcpInfo` like the other sections. Verify the exact flags against current Claude Code docs; offer the same for OpenAI Codex only if it has an equivalent session-only option (e.g. `-c mcp_servers...` overrides), otherwise say so in the report. Quoting must survive PowerShell and bash (paths with spaces).
- Acceptance:
  - [x] AC1: The dialog shows the temporary-session command for the current platform, built from `app.getMcpInfo`, with a copy button (Playwright)
  - [x] AC2: The generated POSIX command, run with a stub `claude` executable on PATH, passes an MCP config that starts the MCP server and lists the tools against a headless engine, and writes no Claude config file (Vitest/integration)
  - [x] AC3: The PowerShell command is correctly quoted for a path with spaces (unit test of the generator; Windows CI runs it through pwsh with a stub if feasible)
  - [x] AC4: Screenshot attached to the report (reviewer check)


### T-106: Flaky A/B toggle timing under load
- Status: done
- Depends: T-104
- Attempts: 0/3
- Milestone: M4
- Description: Found while verifying T-104 (`ctest -R "T-080|T-104" --repeat until-fail:20` on bd23526): (1) "T-104 review 3: slowed toggles between versions with different tempos or loops continue within 50 ms" failed once with a 127 ms discontinuity (case "tempos differ (120 and 90 BPM), the old version plays on", seed 3200576039; 40/40 alone afterwards); (2) "T-080 AC2 … less than 500 ms" once measured a 1019 ms toggle (seed 1935565462). Find out whether these are real product delays (e.g. the new version starting late after the load, which T-104 does not compensate) or test-environment stalls, and fix the cause. Never loosen the bounds.
- Acceptance:
  - [x] AC1: Root cause documented in the report with measurements (log of the slow toggle's phases)
  - [x] AC2: `ctest -R "T-080|T-104" --repeat until-fail:50` passes on Linux, also under 2-core load (command output)

### T-107: Exact undo for T-101 value gestures interleaved with ordinary edits
- Status: done
- Depends: T-102
- Attempts: 0/3
- Milestone: M4
- Description: Found in T-102: T-101 stored-value gestures (fader, pan, send, device parameter, clip gain/fades; `storedValuesUndoRecorder`) don't split when an ordinary undoable command changes the same value mid-gesture, so undo-all stops at the live value instead of the pre-gesture value. Apply the T-102 split rule (ADR-087 extension) to these gestures too, reconciling it with the send.add-created gesture semantics (T-101 test "a gesture started by send.add … another step came after the creation").
- Acceptance:
  - [x] AC1: For each T-101 gesture kind, a gesture interleaved with an ordinary edit of the same value undoes and redoes through exact states (Catch2)
  - [x] AC2: Without interleaving each gesture is still exactly one undo step; existing T-101 tests pass unchanged or with a documented reason (Catch2)

### T-108: Keep partial recordings after a crash
- Status: done
- Depends: T-073
- Attempts: 0/3
- Milestone: M4
- Description: Found in T-073 review: after a crash (SIGKILL) mid-take the partial `audio/recording_<n>.wav` stays unreferenced, is never offered by recovery and never cleaned up. Offer it in the recovery dialog/`recovery.list` (as a clip on the armed track at the take's start, if that can be known, or as a loose file), or at least keep and list it; clean up only after the user decided.
- Acceptance:
  - [x] AC1: After SIGKILL during a recording, the next start offers the partial take via `recovery.list` and restoring it gives a clip with the recorded audio (RPC integration)
  - [x] AC2: A discarded offer deletes the partial file; nothing is deleted without a decision (RPC integration)

### T-109: Flaky spectrogram timing test on Windows CI
- Status: done
- Depends: T-062
- Attempts: 0/3
- Milestone: M4
- Description: Found in CI run 51070224316 (Windows, Debug, ctest --parallel): "T-062 extreme options and sample rates return quickly with a valid PNG" took 2.3–2.6 s for 1024×512 renders against its 2 s bound (`tests/unit/SpectrogramTests.cpp:495`). Find out whether the render is genuinely slow on MSVC Debug (e.g. per-pixel juce::Image access, PNG encode) and make it fast, rather than relaxing the bound; the bound protects the agent from slow tool calls.
- Acceptance:
  - [x] AC1: The test passes 10 times in a row on the Windows CI job (Debug, parallel ctest) without changing its 2 s bound (CI evidence, ADR-017)
  - [x] AC2: Linux timings for the same cases do not get worse (unit test output in the report)

### T-110: Windows CI: recording ended early by a MIDI device-list rebuild
- Status: done
- Depends: T-073
- Attempts: 2/3
- Milestone: M4
- Description: Found in CI run 51070224316 attempt 2 (Windows): "T-073 review 6 edit.undo during a recording removes the take" failed because `transport.get.recording` had no `currentBeat`: the take had already ended. The log shows Tracktion "Updating MIDI I/O devices" (it failed to open "Microsoft GS Wavetable Synth" output) after the rig settled, i.e. a late device-list rebuild stopped the recording (ADR-105 known limitation). Make recording robust to Tracktion's device-list rebuilds on Windows (e.g. don't open unused MIDI outputs, settle on Tracktion's own device-change state, or restart/continue the take), not only the test's settle wait.
- Acceptance:
  - [x] AC1: The T-073/T-074 recording tests pass 10 times in a row on the Windows CI job (CI evidence, ADR-017)
  - [x] AC2: A device-list rebuild during a recording either keeps recording or ends the take with a `project.changed` notification that says why (integration test on Linux)

### T-111: Remove the CRASH_TRACER lock inversion in the desktop app
- Status: todo
- Depends: T-106, T-113
- Attempts: 0/3
- Milestone: post-MVP
- Description: Decided 2026-12-23 (coordinator, per orchestrator recommendation; PM can override at the M4 handoff): the CRASH_TRACER part is done in T-113; this task remains post-MVP for Tracktion's other spin waits found while attempting it (RealTimeSpinLock in VolumeAndPanPlugin::getVCAPosDelta/refreshVCATrack (vcaTrackLock), LevelMeasurer, MidiNoteDispatcher, AutomatableEditItem, LockFreeObject, MultipleWriterSeqLock; crill seqlock readers in PlayHead), which still stall the message thread ~950 ms in ~1 of 40 runs of the 1-CPU RT stress test. Likely approach: patch Tracktion's RealTimeSpinLock::lock and seqlock load to back off (sleep) after a bounded spin, in a copied modules tree. Original analysis from T-106: Tracktion's `CRASH_TRACER` pushes onto one global array under a `juce::SpinLock`, taken by the audio thread (DeviceManager callback, ExternalPlugin::applyToBuffer) and many times by the message thread during Edit load/destroy. A real-time thread spinning on it while the message thread is preempted freezes the engine (~1 s on Linux until RT throttling). T-106 avoided it for headless engines only (no RT threads); the desktop app with WASAPI/CoreAudio threads and Tracktion's TIME_CRITICAL/RR graph workers is still exposed, and the array can also allocate on the audio thread past 64 entries. No Tracktion flag disables it. Patch Tracktion locally in the build tree (like the ixwebsocket patch in cmake/Dependencies.cmake) so CrashTracer push/pop are no-ops (Vibe never calls dump/getCrashedPlugins) or lock-free, then measure whether headless engines can use more than one audio CPU again.
- Acceptance:
  - [ ] AC1: With real-time worker threads enabled (desktop-app configuration on Linux), a test reproducing T-106's message-thread stall shows no gap above 50 ms during Edit load/destroy while playing (unit test)
  - [ ] AC2: No lock or allocation from CrashTracer remains on the audio thread (code check in review + test with the patched header)

### T-112: macOS CI: recorded take does not match the test input
- Status: done
- Depends: T-073
- Attempts: 0/3
- Milestone: M4
- Description: Found in CI run 51190448062 (macOS, develop + T-110 + T-106): "T-073 ADR-104 a take survives the graph rebuilds caused by another track's input, arm and monitor changes" failed at tests/unit/RecordingTests.cpp:882 with correlation 0.008 at lag 0 (expected >= 0.99): the take holds something other than the test input (silence or another channel). macOS had not run the recording tests in CI before (its jobs were cancelled or failed earlier). Find the cause (macOS-only device/graph rebuild behaviour, T-110/T-106 interaction, or a test assumption) and fix it.
- Acceptance:
  - [x] AC1: The T-073/T-074/T-110 recording tests pass 10 times in a row on the macOS CI job (CI evidence, ADR-017)
  - [x] AC2: Root cause documented in the report

### T-113: Make Tracktion's CRASH_TRACER record nothing
- Status: done
- Depends: T-106
- Attempts: 0/3
- Milestone: M4
- Description: Split from T-111 (implemented on task/T-111 at e39fbf6). Patch Tracktion locally in the build tree (copied CrashTracer source + module unity file, shared CPM cache untouched) so CrashTracer push/pop do nothing: removes the global SpinLock that T-106 found causing ~1 s freezes with real-time threads, and a possible audio-thread allocation past 64 entries. Nothing in Vibe or Tracktion reads the tracer stack.
- Acceptance:
  - [x] AC1: No lock or allocation from CrashTracer remains on the audio thread: with 100+ nested tracers the tracer stack stays empty on every thread (unit test, all platforms)
  - [x] AC2: In the 1-CPU real-time stress test (desktop-app configuration on Linux), the unpatched build shows T-106's ~950 ms CrashTracer stall and the patched build shows no stall whose stack involves CrashTracer (test output + gdb evidence in the report)
  - [x] AC3: The patch configures and builds on Windows, macOS and Linux CI

### T-114: Shared e2e engine died mid-run on Linux CI
- Status: done
- Depends: T-106, T-110
- Attempts: 0/3
- Milestone: M4
- Description: CI run 51223164031 (develop ca126a9, push, Linux): ctest 660/660 passed, but in Playwright the shared engine stopped answering after test 70 (`deviceParameters.spec.ts:94` keys/wheel/double-click) and 116 later tests failed with "Disconnected" / fixture timeouts; the next develop runs passed. The engine's stderr is not in the CI log, so the cause (crash, assertion, hang, deadlock) is unknown. Make the e2e global setup capture the engine's stderr/exit code/signal into the Playwright output and CI artifacts, then find and fix the cause (reproduce by repeating the e2e suite, e.g. under load; suspects: T-106 single audio CPU, T-110 bounded waits / callback lock, T-107 gesture paths).
- Acceptance:
  - [x] AC1: When the shared e2e engine exits or stops responding, the Playwright output names it and shows the engine's last stderr lines and exit code/signal (Playwright test with a deliberately killed engine)
  - [x] AC2: Root cause documented; the full e2e suite passes 10 times in a row on Linux (command output in the report)

### T-115: Don't drop recorded input when the desktop app's audio device overloads
- Status: todo
- Depends: T-112
- Attempts: 0/3
- Milestone: post-MVP
- Description: Found in T-112: with system devices Tracktion still skips whole blocks while the CPU load is above 0.98, which drops recorded input and freezes the timeline for that block, leaving a gap in the take. Skipping barely protects the listener (an overloaded device glitches anyway). Raise the limit above 1 at least while any input records (restore afterwards), or always; record the choice in an ADR.
- Acceptance:
  - [ ] AC1: With a system-mode engine and simulated overload during a take, the take is one contiguous stretch of the input (unit test like T-112's)
  - [ ] AC2: Outside recording, behaviour follows the ADR (unit test)

### T-116: Windows: a take is sometimes one audio block early
- Status: done
- Depends: T-110, T-112
- Attempts: 0/3
- Milestone: M4
- Description: Still seen on Windows CI after T-110 and T-112: run 51281242036 (develop + T-114) "T-073 AC1 recording compensates the device input and output latency" (tests/unit/RecordingTests.cpp:513, best lag -256 samples, correlation 1), and develop run 51274534767 "T-110 a take is not a block early …" (same 256 <= 48). Linux and macOS repeats are green. Find the remaining Windows-specific path that starts a take one block early (e.g. test device/null device thread timing on Windows, stream-time update vs Tracktion's playhead, timer resolution, the T-110 bounded waits timing out) and fix it; add diagnostics to the failure output if the cause isn't found locally.
- Acceptance:
  - [x] AC1: The recording tests (T-073|T-074|T-110|T-112) pass 10 times in a row on Windows CI in two separate runs (CI evidence, ADR-017)
  - [x] AC2: Root cause documented in the report

### T-117: ASIO driver support on Windows
- Status: in_progress
- Depends: T-070, T-076
- Attempts: 0/3
- Milestone: M4
- Description: PM feedback on the M4 build (2026-12-23): his Focusrite interface offers "ASIO Focusrite" in Ableton, but Vibe DAW's Preferences > Driver lists only "Windows Audio" types, so live guitar/MIDI monitoring has high latency. Steinberg now dual-licenses the ASIO SDK under GPLv3 (press release 2025-10-15), compatible with Vibe DAW's GPLv3. Build the Windows desktop app with `JUCE_ASIO=1`: vendor the headers JUCE needs from the official ASIO SDK 2.3.5 (`https://download.steinberg.net/sdk_downloads/ASIO-SDK_2.3.5_2026-12-10.zip`, SHA-256 ef5c3d2d6ce0ee83adfd90dad9fc1c77a7e0e82e46218312ff610919503d8da6; GPLv3 permits redistribution, and CI then needs no Steinberg download) in `third_party/asiosdk/` with the SDK's LICENSE.txt and a README naming version, URL and hash, add the include path on Windows only, ship its GPLv3 license text in `licenses/` and document it in `docs/THIRD_PARTY.md` (amend ADR-039's `JUCE_ASIO=0`). The "ASIO" device type then appears in `audio.getDevices`, Preferences and MCP with each installed ASIO driver; selecting it, sample rate and buffer size, stored choice and restore work as for other types (ASIO uses one device for input and output). Headless/tests never register system types (unchanged). Linux/macOS builds unaffected.
- Acceptance:
  - [ ] AC1: The Windows CI build compiles with `JUCE_ASIO=1` against the pinned SDK, and the desktop app's `--smoke-test` reports "ASIO" among the registered device types (CI evidence, ADR-017)
  - [ ] AC2: The vendored headers are byte-identical to the pinned SDK zip (checked by a script or test given the zip); license text is shipped in the Windows artifact's `licenses/` and listed in `docs/THIRD_PARTY.md`
  - [ ] AC3: Device-type handling for single-device types (input and output on the same ASIO driver, no separate input list) is covered by a unit test with a fake device type, and Preferences shows only one device selector for such types (Playwright)
  - [ ] AC4: Linux and macOS builds and all existing tests stay green
