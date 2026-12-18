# Vibe DAW

An Ableton-style desktop DAW designed to be operated by AI agents through MCP, including "ears"
(audio analysis), while remaining fully usable without AI. Licensed under GPLv3.

Status: pre-alpha, milestone M0 (foundation). See `docs/PROGRESS.md`.

## Documents

- [Product requirements](docs/PRD.md) (Polish)
- [Architecture](docs/ARCHITECTURE.md)
- [Backlog](docs/BACKLOG.md) · [Progress](docs/PROGRESS.md) · [Decisions](docs/DECISIONS.md)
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

## How development works

Development is driven by Claude Code agents:

- `scripts/setup.sh` — one-time setup per clone (git hooks).
- `scripts/run-orchestrator.sh` — starts the autonomous loop (`claude --agent orchestrator`).
  It picks ready tasks from the backlog, delegates them to developer, tester and reviewer subagents,
  integrates verified work into `develop` and continues until nothing is ready.
- `touch .claude/STOP` — lets the orchestrator stop gracefully.
- `main` is updated only via pull requests from `develop` merged by the product manager.

Agents: `.claude/agents/` · Procedures: `.claude/skills/` · Enforced rules: `.claude/settings.json`
hooks and `scripts/githooks/` · Self-test: `scripts/hooks/selftest.sh`.
