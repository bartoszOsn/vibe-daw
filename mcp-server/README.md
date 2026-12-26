# Vibe DAW MCP server

MCP server (stdio transport, official `@modelcontextprotocol/sdk`) that lets an AI client such as Claude
Code operate Vibe DAW. Every engine command marked `"mcp": true` in `schema/commands/` is one MCP tool;
a tool call is forwarded to the engine as a JSON-RPC request over its localhost WebSocket (ADR-018).

## Build

Requires Node 22.12+ and pnpm 10 (repo root):

```sh
pnpm install
pnpm --filter @vibe-daw/mcp-server build      # -> mcp-server/dist/main.js
```

`dist/main.js` is self-contained (T-100): esbuild bundles the schema package and all npm dependencies into it, so
the single file runs with plain `node` without `node_modules`. `dist/THIRD_PARTY_LICENSES.txt` lists the licenses of
the bundled packages. The desktop app build copies both into the app (next to the executable in
`mcp-server/dist/`, or `Contents/Resources/mcp-server/dist/` in the macOS app).

The engine is built with CMake (`cmake --preset linux-debug && cmake --build --preset linux-debug`),
which produces `build/linux-debug/bin/vibe-engine`.

## "Connect AI" in the app

The **Connect AI** button in the top bar of the UI shows ready-to-copy setup for Claude Desktop, Claude Code,
OpenAI Codex (ChatGPT plans) and a generic `mcpServers` JSON, filled in with the running engine's URL and the
absolute path of `dist/main.js` (T-099). Both come from the read-only command `app.getMcpInfo` (MCP tool
`get_mcp_info_app`). The engine finds the server through its `VIBE_MCP_SERVER` environment variable (absolute path
of `main.js`), otherwise as `mcp-server/dist/main.js` next to the executable (inside `Contents/Resources` of the
macOS app), otherwise in the nearest Vibe DAW source checkout above the executable (so a development build under
`build/` finds this package once it is built).

## Add it to Claude Code

Run these from the repository root (`$PWD` must be the repo root, so the paths are absolute).

**Option A: the server starts its own headless engine** (simplest; the engine stops with the server):

```sh
claude mcp add vibe-daw -- node "$PWD/mcp-server/dist/main.js" --spawn-engine "$PWD/build/linux-debug/bin/vibe-engine"
```

**Option B: connect to an engine that is already running** (desktop app, or
`build/linux-debug/bin/vibe-engine --headless`, default port 7653):

```sh
claude mcp add vibe-daw -e VIBE_ENGINE_URL=ws://127.0.0.1:7653 -- node "$PWD/mcp-server/dist/main.js"
```

**Read-only mode** (PRD §3 "only answer questions"): add `--read-only` to either option. The server then
connects to the engine with read access (`ws://127.0.0.1:7653/?access=read`) and lists only the tools
that change nothing (queries and analysis, `mutates: false` in the schema). The engine itself enforces this:
on a read connection every command with `mutates: true` fails with `permission_denied` (JSON-RPC `-32012`),
even if a client sends it directly, so the agent cannot change the project, write files, touch devices or
start the transport. A second server name lets you keep both modes side by side:

```sh
claude mcp add vibe-daw-readonly -e VIBE_ENGINE_URL=ws://127.0.0.1:7653 -- node "$PWD/mcp-server/dist/main.js" --read-only
```

Use read-only mode with an engine that is already running (the desktop app, Option B): `--read-only` together
with `--spawn-engine` works, but the spawned engine starts with an empty project and `project.open` is a
mutating command, so there is nothing to look at.

Add `--scope user` to make it available in every project. Check it with:

```sh
claude mcp list          # vibe-daw: node .../mcp-server/dist/main.js ... - Connected
claude mcp get vibe-daw
```

Then, in a new Claude Code session, `/mcp` shows the server and its tools; ask for example
"Create a MIDI track called Bass and list the tracks". Remove it with `claude mcp remove vibe-daw`.

On Windows use the engine path `build\windows-debug\bin\vibe-engine.exe` (or your preset's output).

## Options

| Flag / variable                               | Meaning                                                                                                   |
| --------------------------------------------- | --------------------------------------------------------------------------------------------------------- |
| `--engine-url <url>` / `VIBE_ENGINE_URL`      | Engine WebSocket URL (default `ws://127.0.0.1:7653`). The flag wins.                                      |
| `--spawn-engine <path>` / `VIBE_SPAWN_ENGINE` | Start `<path> --headless --port 0 --exit-on-stdin-eof`, read its `VIBE_RPC_PORT=` line and connect to it. |
| `--read-only`                                 | Connect with read access (`?access=read`) and list only `mutates: false` tools (see above).               |

The server connects to the engine lazily on the first tool call and reconnects on the next call after the
connection was lost, so it starts (and lists its tools) even when the engine is not running yet. A call that
cannot reach the engine returns a tool error with code `engine_unavailable`. All logs go to stderr.

Tool error codes produced by the server itself (engine errors keep the engine's code, e.g. `track_not_found`):

| Code                 | Meaning                                                                                         |
| -------------------- | ----------------------------------------------------------------------------------------------- |
| `engine_unavailable` | The engine cannot be reached or the connection was lost.                                        |
| `engine_timeout`     | The engine did not answer within 55 s (below the 60 s default request timeout of MCP clients).  |
| `engine_busy`        | A queued call was never sent, because the engine did not finish the call before it (see below). |
| `not_sent`           | The call depended on one before it that was cancelled, failed or timed out (see below).         |
| `engine_exited`      | `--spawn-engine` only: the spawned engine exited; `data` has `exitCode` and `signal`.           |

An unknown tool name is a JSON-RPC protocol error (`-32602` Invalid params), as the MCP spec requires.

### Queue for analyses, renders and exports (T-209)

`analyze_audio`, `audition_plugin`, `detect_masking` (T-150), `render_project` and `export_audio` go to the engine one after
another, in the order in which the client sent them (`src/engineQueue.ts`). All other calls are sent at once, and the engine answers them while
it renders (T-213). Two kinds of calls do not overtake a call that still waits in the queue:

- A call that replaces the project (`new_project`, `open_project`, `switch_version`, `toggle_ab_version`,
  `restore_recovery`) waits until those before it have been sent. It does not wait for their results, because the engine
  renders a copy of the project. Every call sent after it waits until the engine has answered it, except
  `stop_transport` and `pause_transport` (they wait only behind another call that changes the transport).
- A call that names the file of a waiting `render_project` or `export_audio` (e.g. `import_audio_clip`) waits until that one
  has been sent, and the calls sent after it wait behind it. From there on the engine keeps the order.

Rules of the queue:

- The 55 s limit of a queued call starts when it is sent. An `engine_timeout` says how long it waited before and how long
  it ran (`data.waitedMs`, `data.ranMs`).
- After a timeout or a cancellation the engine still works on the call, so the next one in the queue is sent when the engine
  has answered. When the engine has worked on one call for 5 minutes, the calls that wait for it fail with `engine_busy`, and
  so does every new one that would have to wait, until the engine answers.
- A call that is cancelled while it waits is never sent. If the connection to the engine is lost, the waiting calls fail,
  too: a restarted engine has an empty project.
- If a call that replaces the project is cancelled, fails or times out, all calls sent after it that still wait fail with
  `not_sent`: they were meant for the other project. The same happens to a call that waits for the file of a render, and to
  those after it, if the render is cancelled before it is sent.
- A waiting call sees the changes sent before it starts. Its result then has a `note` that names them (only tools that
  can change what is measured). If it runs too long, the error names them.
- If the client sends a `progressToken`, it gets `notifications/progress` when the call starts to wait, when it starts to
  run, and every 5 s.

Limits of the clients: Claude Code allows a call about 28 hours, and 30 minutes without an answer or progress (stdio
servers; `MCP_TOOL_TIMEOUT`, `CLAUDE_CODE_MCP_TOOL_IDLE_TIMEOUT`). MCP SDK clients stop after 60 s by default, unless they set
a longer `timeout` or `resetTimeoutOnProgress`; for those, waiting counts.

### Spawned engine lifetime (`--spawn-engine`)

- When the server is asked to stop (stdin EOF, SIGINT/SIGTERM/SIGHUP), it shuts the engine down cleanly (unsaved work
  gets a last recovery copy) and exits only after the engine has. An engine that is still running after 10 s is killed.
  A fatal error of the server stops the engine too.
  Closing a terminal (SIGHUP to server and engine) is a clean shutdown too.
- If the server is killed (`SIGKILL`, crash), the engine still stops: it runs with `--exit-on-stdin-eof`
  and its stdin is a pipe held only by the server, so the OS closes it when the server dies. The engine then shuts down
  cleanly on its own. Not on Windows: there the system ends the engine together with the server, without a last recovery
  copy. That includes an MCP client that ends the server before the engine has finished (the MCP SDK waits 2 s).
- If the engine crashes, the next tool call returns `engine_exited` (the unsaved project is lost) and starts a
  new engine with an empty project in the same call; the call after that works normally. A call that was in
  flight when the engine died also gets `engine_exited`, and then the next call restarts without an error.

## Tools

Tool name = command name `<noun>.<verb>` mapped to `<verb>_<noun>`, both parts converted from camelCase to
snake_case; for the verb `list` the noun gets a plural `s` (unless it already ends in `s`). Examples:

| Command                    | Tool               |
| -------------------------- | ------------------ |
| `project.get`              | `get_project`      |
| `track.create`             | `create_track`     |
| `track.list`               | `list_tracks`      |
| `edit.undo`                | `undo_edit`        |
| `clip.createMidi` (future) | `create_midi_clip` |

The server refuses to start if two commands map to the same tool name (also checked by the tests).

Exceptions (T-066), because the generated names read badly: `analysis.analyze` is `analyze_audio` (not
`analyze_analysis`) and `analysis.audition` is `audition_plugin` (not `audition_analysis`); likewise
`analysis.detectTempo` is `detect_tempo` (T-133), `analysis.masking` is `detect_masking` (T-150),
`export.audio` is `export_audio` (T-083), `recovery.list` is `list_recoveries` (T-086), and the device settings
tools (T-070) are `get_audio_devices`, `set_audio_device`, `list_midi_inputs`, `set_midi_input_enabled` and
`set_midi_input_controller` (T-190); the sample folder tools (T-148) are `get_sample_folders`, `add_sample_folder`,
`remove_sample_folder` and `list_sample_subfolders`. For files that are not in the project (T-149) there are
`analyze_file` (`analysis.analyzeFile`), `start_sample_preview`, `stop_sample_preview`, `get_sample_preview`,
`set_sample_preview_volume` and `get_sample_peaks`.

- Description = command `description` plus a generated line with the result fields ("Returns {clip: Clip}."); input
  schema = the command's params JSON Schema (with `$ref`s resolved). Queries (`mutates: false`) carry
  `readOnlyHint: true`.
- Descriptions in the schema name other commands (`notes.list`); the server writes the tool names (`list_notes`). Names in
  double quotes are values, such as the label of an undo step, and stay.
- Output schemas are not listed (T-192): they were 80 % of the list, and Claude Code and Codex do not pass them to the
  model. `structuredContent` is returned all the same.
- `describe_tool` is the only tool that is not an engine command: the server answers it itself. `{tool}` returns one
  tool in full (with the command's `details` and its result schema), `{type}` one type such as `Clip`.
- The size of the list is limited by `test/toolList.test.ts`; see "Text for agents" in `schema/README.md`.
- Results: the result as JSON text content (without indentation) plus the same object as `structuredContent`. It is the
  engine's result, except for the tools under "Shorter results".
- Errors from the engine (invalid params, `track_not_found`, ...) are tool results with `isError: true` and
  text `{"error": {"code", "message", "data"?}}` where `code` is the engine's `error.data.code`.
- `null` for an optional argument is treated as absent (removed before forwarding; the engine does the same).

### Shorter results (T-208)

Results stay in an agent's context, so the server leaves out what a call did not ask for (`src/shortResults.ts`,
`src/batchEdit.ts`). The engine's results do not change, and the descriptions say what is missing.

- Tools that change tracks, their mixer settings or sends return each track with `clipCount` instead of `clips` (type
  `TrackWithoutClips`). Not `duplicate_track`: the ids of its clips are new.
- `get_project` and `list_tracks` take `trackIds` (only these tracks; an unknown id is an error) and `clips: false`
  (`clipCount` instead of the clips). Without arguments they return everything.
- `batch_edit` takes tool names as well as command names as `method`, with the arguments of the tool. `results: "ids"`
  reduces the result of each command to ids: of all it created and of the object it changed or removed. The default,
  `"full"`, is what each tool returns by itself. References such as `{"$result": 0, "path": "clip.id"}` (T-212) go to the
  engine unchanged, which looks them up in its complete results, whatever `results` says.

### Analysis tools: spectrogram as image content (T-066)

`analyze_audio` and `audition_plugin` ("ears") return:

1. a text item with the plain-English `description`;
2. a text item with the other statistics as JSON (levels, spectrum, ...; `spectrogram` without the bytes);
3. unless `spectrogram: false`, one `image` item (`mimeType: "image/png"`, base64 data) with the spectrogram.

`structuredContent` holds the full result (with `description`, without the base64 bytes). The `spectrogram` argument
is `true` (default, 1024x512 px), `false` (no image, faster) or `{width, height}` (each side 128..1024 / 96..1024
px); the server always asks the engine for the PNG bytes (`spectrogram.base64`). Size cap: at most 1024 px per side
(engine) and at most 1,000,000 bytes of PNG (server, `MAX_SPECTROGRAM_IMAGE_BYTES`); a larger PNG is not attached
and a text item names its file path instead. The default image is typically far below the cap (see the tests).

## Development

```sh
pnpm --filter @vibe-daw/mcp-server typecheck
pnpm --filter @vibe-daw/mcp-server lint
pnpm --filter @vibe-daw/mcp-server test   # needs the engine binary
```

The integration tests start `build/linux-debug/bin/vibe-engine` (override with `VIBE_ENGINE_BIN`) and
`dist/main.js` (built by the test setup) and talk to it with the SDK's stdio client.
`src/engineClient.ts` is the reusable Node JSON-RPC client of the engine.

`test/m1Scenario.integration.test.ts` (T-036) builds a short song only through MCP tools and compares the
normalized `get_project` snapshot (plus `list_notes` of each MIDI clip) with `test/fixtures/m1-scenario.json`
(ids, the project folder and hashes are replaced by placeholders, see `normalizeSnapshot`). After an intended
change, regenerate the fixture and review the diff:

```sh
VIBE_UPDATE_GOLDENS=1 pnpm --filter @vibe-daw/mcp-server exec vitest run test/m1Scenario.integration.test.ts
git diff mcp-server/test/fixtures/m1-scenario.json
```

Real-AI scenarios (Claude Code operating the DAW through this server, plus a checker of the result) and a
shell bridge to the tools for agents without native MCP (`tests/ai/mcp-call.mjs`) are described in
[`tests/ai/README.md`](../tests/ai/README.md).
