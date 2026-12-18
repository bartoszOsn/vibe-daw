---
name: implement-task
description: How a developer implements a Vibe DAW backlog task - workflow, coding rules, realtime-audio rules and definition of done. Use when implementing or fixing a task.
---

# Implement a task

## Workflow
1. Read the task block, `CLAUDE.md`, the relevant parts of `docs/ARCHITECTURE.md` and nearby code.
2. Write failing tests for each acceptance criterion first where practical (name: `T-NNN ACn <what>`).
3. Implement the smallest change that satisfies the criteria. No speculative features.
4. Build and run tests (skill `run-tests`). Iterate until green.
5. Self-check with the list below, then commit on the task branch.

## Rules
- State changes only through commands in `engine/commands`; new commands start in `schema/`.
- Audio thread: no allocation, locks, logging, I/O or exceptions. Use lock-free FIFOs / atomics.
- C++: RAII, `std::unique_ptr` ownership, no raw `new`/`delete`, `const` by default, no global mutable state.
- TypeScript: strict, no `any` without a justification comment, UI state derived from engine events.
- Every new command: schema, handler, undo (if undoable), unit test, RPC exposure, MCP tool if `mcp: true`.
- New dependency: pinned version, GPLv3-compatible license, recorded as an assumption in your final message.
- Keep diffs focused on the task. Refactors outside the task need the orchestrator's approval.

## Definition of done (developer side)
- [ ] Each acceptance criterion has a test or a documented manual check.
- [ ] Build passes; the full relevant test suite passes locally.
- [ ] No new compiler warnings; formatters applied (the PostToolUse hook formats edited files).
- [ ] Work committed on `task/T-NNN`; nothing pushed.
