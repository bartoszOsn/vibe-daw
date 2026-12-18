# Vibe DAW

An Ableton-style desktop DAW designed to be operated by AI agents through MCP, including "ears"
(audio analysis), while remaining fully usable without AI. Licensed under GPLv3.

Status: pre-alpha, milestone M0 (foundation). See `docs/PROGRESS.md`.

## Documents

- [Product requirements](docs/PRD.md) (Polish)
- [Architecture](docs/ARCHITECTURE.md)
- [Backlog](docs/BACKLOG.md) · [Progress](docs/PROGRESS.md) · [Decisions](docs/DECISIONS.md)
- [Agent and contributor rules](CLAUDE.md)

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
