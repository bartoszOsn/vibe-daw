# Architecture

Status: approved by PM on 2026-12-18 (see ADR-001..ADR-006 in `docs/DECISIONS.md`).
Changes beyond this document need a new ADR and, if significant, PM approval.

## 1. Overview

```
+---------------------------- Desktop app (app/) ----------------------------+
|  Native window (JUCE)  ──hosts──>  WebView (WebView2 / WKWebView)           |
|                                     └─ UI: React + TypeScript (ui/)         |
|                                            │ WebSocket JSON-RPC             |
|  Engine (engine/, C++20, Tracktion Engine) ◄┘                               |
|    ├─ Command layer  (every state change)                                   |
|    ├─ Project model  (tracktion::Edit wrapped)                              |
|    ├─ Audio I/O, recording, VST3 hosting (JUCE / Tracktion)                 |
|    ├─ Versioning (snapshots, A/B)                                           |
|    ├─ Analysis ("ears": offline render, FFT, LUFS, spectrogram PNG)         |
|    └─ RPC server  (localhost WebSocket, JSON-RPC 2.0)                       |
+-----------------------------------▲-----------------------------------------+
                                    │ WebSocket JSON-RPC (same commands)
                   mcp-server/ (TypeScript, MCP SDK, stdio) ◄── AI client (Claude Desktop, Claude Code, …)
```

The engine can also run **headless** (`vibe-engine --headless`): no window, offline/null audio device,
RPC server on. Tests, the browser-hosted UI and the MCP server all use this mode on Linux.

## 2. Repository layout

| Path | Contents |
|---|---|
| `engine/` | C++ static library + `vibe-engine` headless executable |
| `engine/commands/` | Command definitions and handlers (the only way to mutate state) |
| `engine/model/` | Wrappers over `tracktion::Edit` (tracks, clips, notes, automation, mixer) |
| `engine/analysis/` | Offline render and audio analysis |
| `engine/versioning/` | Project snapshots and A/B |
| `engine/rpc/` | WebSocket JSON-RPC server |
| `app/` | Desktop shell: window, WebView, engine startup, packaging |
| `ui/` | React + TypeScript UI (Vite). Runs in WebView or a browser |
| `mcp-server/` | MCP server (TypeScript, official SDK, stdio) |
| `schema/` | Single source of truth for commands (JSON Schema); generates C++ and TS types |
| `tests/` | C++ unit tests (Catch2), golden renders, acceptance tests, test VST3 plugin |
| `scripts/` | Backlog tool, worktree tool, hooks, setup |

## 3. Command layer

- Each command: name (`track.create`, `clip.createMidi`, `mixer.setVolume` …), JSON Schema for params and result, handler in C++, undoable unless marked otherwise.
- UI, MCP and tests call commands via RPC (`method` = command name). C++ tests may call handlers directly.
- Events: the engine publishes state-change notifications (`project.changed` with a diff) so the UI stays in sync with changes made by the agent. After connecting, a client receives `project.changed` broadcasts reliably only once its first request has completed, so clients should call `project.get` right after connecting.
- Read access (queries) uses the same mechanism (`project.get`, `track.list` …).

## 4. Audio

- Tracktion Engine owns the playback graph, recording, plugin hosting (VST3), rendering.
- Audio thread rules: no allocation, locks, logging or I/O. Communication via lock-free FIFOs.
- Built-in instruments/effects: Tracktion's internal plugins first (e.g. 4OSC synth, sampler, EQ, compressor, reverb, delay), custom ones only when needed.
- Export: WAV via JUCE; MP3 via LAME (LGPL).

## 5. "Ears" (analysis)

- Offline render of a track, a set of tracks, or the master for a time range.
- Outputs: loudness (LUFS integrated/short-term), peak/true-peak, RMS, spectral balance per band, spectrogram PNG, short text description generated from the stats.
- Plugin audition: render a reference MIDI phrase through an instrument/preset and analyse it.

## 6. Versioning

- A project version = snapshot of the Edit state (XML) + references to audio files (content-addressed, never duplicated).
- Stored in the project folder (`.vibe/versions/`). Operations: save version, list, switch, A/B toggle, diff summary.

## 7. MCP server

- TypeScript, official `@modelcontextprotocol/sdk`, stdio transport (launched by the AI client).
- Tools map to commands; tool schemas are generated from `schema/`.
- Images (spectrograms) returned as MCP image content.
- Permission levels (full edit / read-only) enforced in the engine, not only in MCP.

## 8. Testing strategy

| Level | Tool | Runs |
|---|---|---|
| Engine unit | Catch2 | every task |
| Golden renders | Catch2 + audio compare (tolerance) | every task touching audio |
| RPC/MCP integration | Vitest + scripted MCP client against headless engine | every task touching commands |
| UI | Playwright against `ui/` in a browser + headless engine; screenshots reviewed by agents | every task touching UI |
| VST3 hosting | Test plugin built in `tests/plugins/` + one open-source plugin | every task touching plugins |
| Cross-platform | GitHub Actions: Linux, Windows, macOS | every push to `develop` |
| Real-AI scenarios | `claude -p` with MCP config performs a scripted musical task; test checks project state | once per milestone |

## 9. Build

- CMake ≥ 3.25 with presets (`cmake --preset linux-debug` …), dependencies via CPM (JUCE, Tracktion Engine, Catch2).
- Node 22 + pnpm workspaces for `ui/`, `mcp-server/` and the `@vibe-daw/schema` TS package.
- Command codegen: `schema/codegen/generate.py` (Python 3.10+, stdlib only) run by CMake on every build; C++ JSON via nlohmann/json (ADR-013).
- Linux build deps for JUCE are installed by `scripts/setup.sh`.
