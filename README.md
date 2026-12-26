# Vibe DAW

An Ableton-style desktop DAW designed to be operated by AI agents through MCP, including "ears"
(audio analysis), while remaining fully usable without AI. Licensed under GPLv3.

Status: pre-alpha, MVP complete. See `docs/PROGRESS.md`.

## Documents

- [User manual](docs/manual/README.md)
- [Product requirements](docs/PRD.md) (Polish)
- [Architecture](docs/ARCHITECTURE.md)
- [Backlog](docs/BACKLOG.md) · [Progress](docs/PROGRESS.md) · [Decisions](docs/DECISIONS.md) (newer: `docs/decisions/`)
- [Agent and contributor rules](CLAUDE.md)

## Building (Linux)

Requires CMake >= 3.25 and clang-format >= 16 (Ubuntu 24.04 or newer; `scripts/setup.sh` checks this).

```sh
scripts/setup.sh                          # git hooks + build dependencies (apt, Debian/Ubuntu)
export CPM_SOURCE_CACHE=$HOME/.cache/CPM  # optional: share JUCE/Tracktion downloads between checkouts
cmake --preset linux-debug && cmake --build --preset linux-debug
ctest --preset linux-debug
build/linux-debug/bin/vibe-engine --version
```

Presets for Windows (`windows-debug`/`windows-release`, Visual Studio 2022) and macOS
(`macos-debug`/`macos-release`, Ninja) are in `CMakePresets.json`.

The playback performance benchmark (16 MIDI tracks with synth + EQ + compressor, 2 returns; offline render
speed and overruns during 30 s of real-time playback) is not part of the normal suite. It runs weekly and on
manual dispatch (`.github/workflows/benchmark.yml`), or locally in a Release build:

```sh
cmake --preset linux-release -DVIBE_BUILD_BENCHMARKS=ON
cmake --build --preset linux-release --target vibe-benchmarks
ctest --preset linux-release -L benchmark --verbose   # prints "T-051 BENCHMARK ..." lines
```

## Desktop app

`app/` builds the desktop app ("Vibe DAW": a window with the UI in WebView2 on Windows / WKWebView on macOS and
the engine in-process). It is built by default on Windows and macOS; on Linux pass `-DVIBE_BUILD_APP=ON`
(needs `libwebkit2gtk-4.1-dev libgtk-3-dev`). Build the UI first; the build copies `ui/dist` into the app:

```sh
pnpm install && pnpm --filter ui build
cmake --preset windows-debug && cmake --build --preset windows-debug
"build/windows-debug/app/VibeDAW_artefacts/Debug/Vibe DAW.exe" --smoke-test   # exits 0 when the UI loaded the project
```

There are two kinds of the app, chosen with the CMake variable `VIBE_CHANNEL` (docs/decisions/T-221.md):

| Kind | Command on Windows (Ninja, from a VS developer shell) | Differences |
|---|---|---|
| staging, for testing | `cmake --preset windows-ninja-staging && cmake --build --preset windows-ninja-staging` | **Help → Developer Tools** (or F12) opens DevTools; the browser's own menu, reload and other shortcuts are off, as in production; warnings and errors of the C++ engine are in their console, marked `[engine]`; the version says "(staging)" |
| production, for users | `cmake --preset windows-ninja-production && cmake --build --preset windows-ninja-production` | no DevTools |

Both are optimised builds, in `build/<preset>/app/VibeDAW_artefacts/Release`. The debug presets build the staging kind; other
builds are production unless they get `-DVIBE_CHANNEL=staging`. `--smoke-test=devtools` checks an app of either kind.

The engine listens on ws://127.0.0.1:7653 (another free port if that one is taken; `--port N` to choose), so the
MCP server can drive the open app. On Windows, CMake downloads the pinned Microsoft.Web.WebView2 SDK from nuget.org.

Sound: the app plays through the system's default output device (WASAPI shared mode on Windows, CoreAudio on
macOS, ALSA on Linux). If none can be opened it logs why and falls back to a silent null device;
`transport.get` reports the device as `audioOutput` (`isNull: true` = nothing is audible).
`--smoke-test=audio-output` logs that device (`VibeDAW: audio output {...}`) after the UI has loaded.
The headless engine (`vibe-engine --headless`) never opens an audio device.

Files: in the app, File > Open…, Save As… and "Import audio…" use the operating system's dialogs, and audio files
(WAV, AIFF, FLAC) dragged from the file manager onto an audio track are imported. This goes through the desktop
bridge `window.vibeNative` (`app/bridge/vibeNativeBridge.js`); `--smoke-test=bridge` checks that it is present
and answers a ping. In a plain browser the UI asks for paths in a small dialog instead.

Plugin windows: `device.openEditor` / `device.closeEditor` (e.g. from an agent over MCP) open and close a VST3
device's own editor in a separate window, titled "<track> - <device>"; knob moves in it are undoable steps
(`device.setParameter`). The headless engine answers `not_supported`. `--smoke-test=plugin-editor
--smoke-test-plugin <absolute path to VibeTestGain.vst3>` opens, focuses and closes the test plugin's editor.

### Running a CI build (no compiler needed)

CI runs for code on `develop`, and those of branches that change the app or its build, upload the optimised staging app
as the artifact `VibeDAW-windows-staging` (kept for 14 days). A manual run (**Run workflow**) does so for any branch, and
with "Also upload the production app" also gives `VibeDAW-windows-production`. Every run that builds also uploads the slow
debug app `VibeDAW-windows-debug`; runs with macOS upload `VibeDAW-macos-debug`.

1. On GitHub open **Actions → CI**, pick a green run (e.g. the latest on `develop`) and download
   `VibeDAW-windows-staging` from the **Artifacts** section at the bottom of the run page.
2. Unzip it to any folder (keep `Vibe DAW.exe` next to its `ui` folder) and double-click `Vibe DAW.exe`.
3. Requirements: Windows 10/11 x64 with the Microsoft Edge WebView2 Runtime (preinstalled on current Windows
   10/11; otherwise install the "Evergreen" runtime from Microsoft). No Visual C++ redistributable is needed.
4. The app is unsigned, so Windows SmartScreen may show "Windows protected your PC": click
   **More info → Run anyway**.

macOS: unzip the artifact, then unzip `Vibe DAW.app.zip`. The app is unsigned, so Gatekeeper blocks a
double-click; right-click the app → **Open** (or run `xattr -dr com.apple.quarantine "Vibe DAW.app"`).

## How development works

Development is driven by Claude Code agents:

- `scripts/setup.sh` — one-time setup per clone (git hooks).
- `scripts/run-orchestrator.sh` — starts the autonomous loop (`claude --agent orchestrator`).
  It picks ready tasks from the backlog in Notion, delegates them to developer, tester and reviewer subagents,
  integrates verified work into `develop` and continues until nothing is ready.
- `touch .claude/STOP` — lets the orchestrator stop gracefully.
- `main` is updated only via pull requests from `develop` merged by the product manager.

Agents: `.claude/agents/` · Procedures: `.claude/skills/` · Enforced rules: `.claude/settings.json`
hooks and `scripts/githooks/` · Self-test: `scripts/hooks/selftest.sh`.
