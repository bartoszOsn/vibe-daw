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
