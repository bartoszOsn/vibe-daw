# Real-AI scenarios (`tests/ai`)

A real AI agent (Claude Code) gets a natural-language music request, operates Vibe DAW only through the MCP
server, and a checker then asserts the resulting project state. This tests the whole product promise ("an AI
can make music with Vibe DAW"), not just individual commands. **Not run in CI**: it needs a signed-in Claude
Code (subscription or API key) and its result is not deterministic.

| File                                   | Purpose                                                                                     |
| -------------------------------------- | ------------------------------------------------------------------------------------------- |
| `<name>.md`                            | A scenario. Only its `## Prompt` section is sent to the agent; the rest documents it.       |
| `run-scenario.sh` / `run-scenario.ps1` | Harness: engine + MCP config + `claude -p` + checker (bash / Windows PowerShell).           |
| `engine.sh`                            | Starts/stops a headless engine on a free port (`start <dir>` prints its URL, `stop <dir>`). |
| `mcp-call.mjs`                         | Shell bridge to the MCP tools for agents without native MCP.                                |
| `check.mjs`                            | Standalone checker against a running engine or a saved state file.                          |
| `setup.mjs`                            | Builds a scenario's prepared starting project through MCP tools (no-op for empty starts).   |
| `prompt.mjs`                           | Prints a scenario's prompt (`--bridge`: plus how to use `mcp-call.mjs`).                    |
| `CHECKERS.md`                          | What each checker accepts: the answers. Not for an agent that runs a scenario.              |
| `lib/m1LoopChecker.mjs`                | The checker rules of `m1-loop` (pure function, unit-tested).                                |
| `lib/m2MixProject.mjs`                 | The prepared project of `m2-mix` (drums, bass, chords), built through MCP tools.            |
| `lib/m2MixChecker.mjs`                 | The checker rules of `m2-mix` (pure function, unit-tested).                                 |
| `lib/m3ListenProject.mjs`              | The prepared project of `m3-listen` and its baseline.                                       |
| `lib/m3ListenChecker.mjs`              | The checker rules of `m3-listen` (pure function, unit-tested).                              |
| `lib/m4VersionsProject.mjs`            | The prepared project of `m4-versions` (verse + chorus) and its checker's engine reads.      |
| `lib/m4VersionsChecker.mjs`            | The checker rules of `m4-versions` (pure function, unit-tested).                            |
| `lib/mp3Header.mjs`                    | MP3 frame header parser (bit rate, sample rate, duration) used by the m4-versions checker.  |
| `lib/toolCalls.mjs`                    | Reads the agent's tool calls from a stream-json transcript or the bridge's call log.        |
| `lib/mcpStdio.mjs`                     | Tiny dependency-free MCP stdio client used by the bridge and the checker.                   |

**The scenario files `<name>.md` hold answers too**: outside `## Prompt` they describe the prepared project and what the
checker asserts (`m3-listen.md` even names the track with the problem). Like `CHECKERS.md`, do not give them to an agent
that runs a scenario; `prompt.mjs` prints the prompt alone.

Scenarios:

- `m1-loop` (M1, starts from an empty project) — "create a 4-bar loop at 100 BPM: a MIDI track with a synth
  playing a C–Am–F–G chord progression, one chord per bar, and a bass line on a second track".
- `m2-mix` (M2, starts from a prepared project with drums, bass and chords tracks, see `m2-mix.md`) — "make
  the chords sit behind the drums: lower them, pan them slightly left, add a reverb return with a send from
  the chords and an EQ cutting their low end".
- `m3-listen` (M3, starts from a prepared project with four tracks, see `m3-listen.md`) — "listen to the mix
  and fix the most obvious problem". The checker also reads the transcript.
- `m4-versions` (M4, starts from a prepared, saved project with a verse and a chorus, see `m4-versions.md`) —
  "save the current state as version 'before', make the chorus louder with an automation rise over the last 2
  bars, save as 'after', compare both versions and export the 'after' version as MP3 320 kbps". The prompt
  names the export file `{{setupDir}}/exports/after.mp3`; the harness fills in `<out>/setup`
  (`prompt.mjs --setup-dir`), and the checker reads the MP3 at that path.

## Prerequisites

- The engine built: `cmake --preset linux-debug && cmake --build --preset linux-debug` (macOS: `macos-debug`;
  Windows: `windows-debug`, binary `build\windows-debug\bin\Debug\vibe-engine.exe`). The scripts look for the
  binary under `build/<preset>/bin`; override with `VIBE_ENGINE_BIN=/path/to/vibe-engine`.
- Node 22.12+ and pnpm 10, then `pnpm install` in the repo root. The MCP server bundle
  `mcp-server/dist/main.js` is rebuilt by `run-scenario` on every run, and by `mcp-call.mjs` / `check.mjs`
  when it is missing or older than `mcp-server/src` or `schema/` (manually:
  `pnpm --filter @vibe-daw/mcp-server build`).
- Claude Code CLI (`npm install -g @anthropic-ai/claude-code`), signed in once interactively (`claude`, then
  `/login`) with a Claude subscription (Pro/Max) or an `ANTHROPIC_API_KEY`. Each run costs one agent session
  (typically a few dozen tool calls).

## Run a scenario (Linux, macOS)

```sh
tests/ai/run-scenario.sh m1-loop
tests/ai/run-scenario.sh m2-mix
tests/ai/run-scenario.sh m3-listen
tests/ai/run-scenario.sh m4-versions
# optional: CLAUDE_MODEL=sonnet, VIBE_AI_OUT=~/vibe-runs/run1, CLAUDE_BIN=/path/to/claude,
#           extra arguments are passed to claude, e.g. tests/ai/run-scenario.sh m1-loop --max-turns 60
```

What it does:

1. `engine.sh start` runs `vibe-engine --headless --port 0` with an isolated HOME (your real settings are not
   touched) and reads the port from its `VIBE_RPC_PORT=<n>` line. Then `setup.mjs <name>` builds the
   scenario's prepared project, if it has one (m2-mix: through MCP tools, files and the saved project folder
   in `<out>/setup/`, log in `setup.txt`); scenarios without one start from the engine's empty project.
2. Writes `mcp-config.json` with only the `vibe-daw` server (`node mcp-server/dist/main.js`,
   `VIBE_ENGINE_URL=ws://127.0.0.1:<n>`).
3. Runs Claude Code isolated from this repository:
   `claude -p --mcp-config mcp-config.json --strict-mcp-config --setting-sources user --tools= --allowedTools mcp__vibe-daw --output-format stream-json --verbose`
   with the prompt on stdin, from a fresh empty temp folder outside the repo (deleted afterwards). Claude
   Code loads `CLAUDE.md` from the working directory and all its parents, so running inside the repo would
   give the agent this project's instructions. `--setting-sources user` skips project/local settings (hooks,
   permissions); `--tools=` (empty list) turns off all built-in tools (Bash, Read, Grep, ...), so the agent
   has only the vibe-daw MCP tools, which `--allowedTools` pre-approves. Your user settings and sign-in are
   still used.
4. Runs `node tests/ai/check.mjs <name> --transcript transcript.jsonl [--baseline setup/<name>-baseline.json]`
   against the engine and stops the engine (also on Ctrl+C or failure). The baseline is passed when the setup
   wrote one (m3-listen).

Exit code: `0` checker passed, `1` checker failed, `2` setup failure (or Claude failed and the check too).
Output folder: by default a new temp folder `$TMPDIR/vibe-ai-<name>-<timestamp>-XXXXXX` (Windows:
`%TEMP%\vibe-ai-<name>-<timestamp>-<random>`), printed at the start and end of the run; choose another with
`VIBE_AI_OUT` / `-Out` (e.g. `tests/ai/out/run1`, git-ignored; the agent still runs from a temp folder). Files:
`setup.txt`, `setup/` (prepared project files of m2-mix/m3-listen/m4-versions; m3-listen and m4-versions also `<name>-baseline.json`, m4-versions the `exports/` folder with the agent's MP3), `prompt.txt`, `mcp-config.json`,
`transcript.jsonl` (full stream-json transcript: every tool call and result), `answer.txt` (the agent's final
message), `claude.stderr`, `state.json` (`get_project`, notes of every MIDI clip and parameters of every device; m3-listen also
the re-analysis of every track, the baseline and the tool calls from the transcript), `check.txt`, `engine/engine.log`.

For a report, quote the tool calls from the transcript, e.g.
`grep -o '"name":"mcp__vibe-daw__[a-z_]*"' transcript.jsonl | sort | uniq -c`, plus `answer.txt` and `check.txt`.

## Run a scenario on Windows

**PowerShell** (recommended; Windows PowerShell 5.1 or PowerShell 7), from the repo root:

```powershell
powershell -ExecutionPolicy Bypass -File tests\ai\run-scenario.ps1 m1-loop
powershell -ExecutionPolicy Bypass -File tests\ai\run-scenario.ps1 m2-mix
powershell -ExecutionPolicy Bypass -File tests\ai\run-scenario.ps1 m3-listen
powershell -ExecutionPolicy Bypass -File tests\ai\run-scenario.ps1 m4-versions
# options: -EngineBin <path to vibe-engine.exe> -Model sonnet -Out C:\temp\run1 -ClaudeBin <path>
```

It does the same steps as the bash script and writes the same files. Windows Defender may ask to allow
`vibe-engine.exe` to listen; it only listens on `127.0.0.1`, so the prompt can be cancelled.

**Git Bash** also works: `tests/ai/run-scenario.sh m1-loop` (paths passed to Node are converted with `cygpath`).
If the engine is not found, set `VIBE_ENGINE_BIN=build/windows-debug/bin/Debug/vibe-engine.exe`.

## The shell bridge (`mcp-call.mjs`)

For an AI agent that has a shell but no native MCP client (e.g. a Claude subagent inside our container, where
`claude -p` cannot sign in). Each call starts the MCP server, connects it to the running engine and calls one
tool through MCP, so the agent uses exactly the same tools, descriptions and errors as a native MCP client. The
engine keeps the project between calls.

```sh
export VIBE_ENGINE_URL=ws://127.0.0.1:<port>          # or --engine-url <url>; default ws://127.0.0.1:7653
node tests/ai/mcp-call.mjs --list                      # "<tool>  <first sentence of its description>"
node tests/ai/mcp-call.mjs --list --json               # full list: name, description, inputSchema
node tests/ai/mcp-call.mjs --describe create_midi_clip # one tool as JSON
node tests/ai/mcp-call.mjs create_track '{"kind":"midi","name":"Bass"}'
echo '{"clipId":"...","notes":[...]}' | node tests/ai/mcp-call.mjs add_notes -   # args from stdin
node tests/ai/mcp-call.mjs --read-only get_project     # read-only connection (mutating tools refused)
node tests/ai/mcp-call.mjs --log calls.jsonl get_project  # also append the call to a call log
```

**Call log** (T-068): with `--log <file>` or `VIBE_AI_CALL_LOG=<file>` each tool call (not `--list`/`--describe`)
appends one JSON line `{"type":"bridge_call","tool","args","isError","time"}` to the file. It is the bridge
flow's tool-call transcript: `check.mjs --transcript <file>` reads it like a `claude -p` stream-json transcript
(`lib/toolCalls.mjs`), so checkers that look at how the agent worked work in both flows. `prompt.mjs --bridge` inlines `VIBE_AI_CALL_LOG` into the bridge commands when it is set, like the URL.

The result is printed as JSON (the tool's `structuredContent`). Exit codes: `0` ok, `1` the tool returned an
error (`{"error":{"code","message","data"}}` on stdout, e.g. `track_not_found`; an unreachable engine is also
a tool error, `engine_unavailable`), `2` usage error, unknown tool, invalid JSON or the MCP server could not be
built or started (message on stderr). `--list` and `--describe` work without an engine. `--verbose` shows the MCP server log.

### Running a scenario with an agent through the bridge

```sh
dir=$(mktemp -d)                                        # engine state dir (pid, url, log, isolated home)
export VIBE_ENGINE_URL=$(tests/ai/engine.sh start "$dir")
node tests/ai/setup.mjs m1-loop --dir "$dir/setup"     # prepared project (m2-mix, m3-listen); m1-loop: nothing to do
export VIBE_AI_CALL_LOG="$dir/calls.jsonl"              # the bridge logs every tool call here (the transcript)
node tests/ai/prompt.mjs m1-loop --bridge --setup-dir "$dir/setup" > "$dir/prompt.txt"   # --setup-dir: m4-versions
#   -> give the text of prompt.txt to the agent (e.g. a Claude subagent with a Bash tool). The --bridge text
#      contains absolute bridge commands with the engine URL inlined, because an agent's shell may not keep
#      environment variables between commands. Tell the agent nothing else about the expected notes.
#      The text also tells the agent not to read or search the repository (the checker in tests/ai/lib
#      encodes the answer); check the transcript that it did not. The hand-made correct state and the fake
#      claude CLI are kept in mcp-server/test/fixtures/, not in tests/ai/.
#   -> save the agent's transcript (tool calls + final answer) for the report.
node tests/ai/check.mjs m1-loop --save "$dir/state.json" --transcript "$dir/calls.jsonl"   # PASS/FAIL per check, exit 0/1
#   m3-listen also needs: --baseline "$dir/setup/m3-listen-baseline.json" (m4-versions: m4-versions-baseline.json)
tests/ai/engine.sh stop "$dir"
```

## The checker (`check.mjs`)

```sh
node tests/ai/check.mjs m1-loop                          # engine at $VIBE_ENGINE_URL (or --engine-url <url>)
node tests/ai/check.mjs m1-loop --save state.json --json # also dump the state, print the result as JSON
node tests/ai/check.mjs m1-loop --state state.json       # check a saved state offline
node tests/ai/check.mjs m3-listen --transcript transcript.jsonl --baseline setup/m3-listen-baseline.json
```

`--transcript <file>` adds the agent's tool calls (a `claude -p` stream-json transcript or a bridge call log; a
missing file counts as no calls) and `--baseline <file>` the prepared project's measurement written by
`setup.mjs`; both are stored in the state (`toolCalls`, `baseline`) and replace those of a `--state` file.
Checkers that do not use them ignore them.

It reads `get_project`, `list_notes` of every MIDI clip and `list_parameters_device` of every device through the MCP server on a **read-only** connection
(it cannot change the project), prints `PASS`/`FAIL` per check with details and exits `0` (all pass), `1` (a
check failed) or `2` (state could not be read, e.g. the engine is unreachable: `engine_unavailable`).

The rules of each checker, the prepared projects and the tests of both are in `CHECKERS.md`. They contain the answers, so
they are kept out of this file: do not give them, or the scenario files, to an agent that runs a scenario.

### Running m2-mix with a real AI (tester)

1. Build the engine and `pnpm install` (see Prerequisites).
2. `tests/ai/run-scenario.sh m2-mix` (Windows: `run-scenario.ps1 m2-mix`), optionally with
   `VIBE_AI_OUT=tests/ai/out/m2-run1`. Exit code 0 = the checker passed.
3. Without a signed-in `claude` (e.g. inside the agent container) use the bridge flow above with `m2-mix` in
   place of `m1-loop` (run `setup.mjs m2-mix --dir "$dir/setup"` before giving the prompt to the agent).
4. For the report quote the tool calls from `transcript.jsonl` (command above), `answer.txt` and `check.txt`.

### Running m3-listen with a real AI (tester)

1. Build the engine and `pnpm install` (see Prerequisites).
2. `tests/ai/run-scenario.sh m3-listen` (Windows: `run-scenario.ps1 m3-listen`), optionally with
   `VIBE_AI_OUT=tests/ai/out/m3-run1`. The checker gets `transcript.jsonl` and the baseline automatically.
   Exit code 0 = the checker passed.
3. Without a signed-in `claude`, use the bridge flow above with `m3-listen`: `setup.mjs m3-listen --dir
"$dir/setup"`, `export VIBE_AI_CALL_LOG="$dir/calls.jsonl"` **before** `prompt.mjs m3-listen --bridge`
   (so the bridge commands in the prompt log every call), give the prompt to the agent, then
   `node tests/ai/check.mjs m3-listen --transcript "$dir/calls.jsonl" --baseline "$dir/setup/m3-listen-baseline.json" --save "$dir/state.json"`.
   Do not tell the agent which track is wrong; the baseline file is in the setup folder, which the agent must
   not read (the bridge prompt forbids reading files).
4. For the report quote the tool calls from the transcript (e.g.
   `grep -o '"name":"mcp__vibe-daw__[a-z_]*"' transcript.jsonl | sort | uniq -c`, or the `tool` fields of
   `calls.jsonl`), `answer.txt` (or the agent's final message) and `check.txt`.

### Running m4-versions with a real AI (tester)

1. Build the engine (with the LAME library, T-092) and `pnpm install` (see Prerequisites).
2. `tests/ai/run-scenario.sh m4-versions` (Windows: `run-scenario.ps1 m4-versions`), optionally with
   `VIBE_AI_OUT=tests/ai/out/m4-run1`. The prompt gets the export path, the checker the baseline and the
   transcript automatically. Exit code 0 = the checker passed.
3. Without a signed-in `claude`, use the bridge flow above with `m4-versions`: `setup.mjs m4-versions --dir
"$dir/setup"`, then `VIBE_AI_CALL_LOG="$dir/calls.jsonl" node tests/ai/prompt.mjs m4-versions --bridge
--setup-dir "$dir/setup" > "$dir/prompt.txt"` (set the log variable only for that command), give the
   prompt to the agent, then
   `node tests/ai/check.mjs m4-versions --transcript "$dir/calls.jsonl" --baseline "$dir/setup/m4-versions-baseline.json" --save "$dir/state.json"`.
4. For the report quote the tool calls (`grep -o '"name":"mcp__vibe-daw__[a-z_]*"' transcript.jsonl | sort |
uniq -c`, or the `tool` fields of `calls.jsonl`), `answer.txt` (or the agent's final message) and
   `check.txt`.

## Adding a scenario

1. Write `tests/ai/<name>.md` with a `## Prompt` section (a natural request: no tool names or note numbers).
   `{{setupDir}}/a/b` in the prompt becomes the native path of `<setup dir>/a/b` (`prompt.mjs --setup-dir`).
2. Add a pure checker in `lib/` and register it in `CHECKERS` in `check.mjs`. Describe its rules in `CHECKERS.md`.
3. If the scenario starts from a prepared project, add a builder in `lib/` (MCP tools only) and register it in
   `SETUPS` in `setup.mjs`. A setup may write `<dir>/<name>-baseline.json`; the harness passes it as `--baseline`.
   If the checker needs more engine reads than `readProjectState`, register them in `COLLECTORS` in `check.mjs`
   (read-only tools only); the agent's tool calls are in `state.toolCalls` when `--transcript` is given.
4. Add unit tests with a hand-made passing state and failing variants in `mcp-server/test/`.
