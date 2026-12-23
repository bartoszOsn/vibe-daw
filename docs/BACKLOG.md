# Backlog

One file per task: `docs/backlog/T-NNN.md`, so teams working in parallel never edit the same file. Edit statuses only
with `python3 scripts/backlog.py` (`claim`, `set`, `attempt`); validate with `python3 scripts/backlog.py validate`.

- Overview: `python3 scripts/backlog.py status` and `ready`; one task: `show T-NNN`.
- First line: `# T-NNN: <title>`, equal to the file name (IDs never reused).
- Fields, in this order: `Status`, `Owner` (optional, set by `claim`: `team-a` or `team-b`), `Depends` (`none` or
  comma-separated IDs), `Attempts` (`n/3`), `Milestone`, `Description`, `Acceptance`.
- Status ∈ `todo`, `in_progress`, `done`, `blocked`, `needs_decision`.
- Acceptance items: `  - [ ] ACn: <measurable criterion> (<how verified>)`. Ticked `[x]` only after the tester's report says PASS.
- `done` requires `docs/reports/T-NNN.md` with `Verdict: PASS` (enforced).
- Planning for parallel work: keep `Depends` minimal and true, and say in the description which area a task touches
  (engine, UI, MCP, app), so two teams can pick tasks that do not collide.

MVP milestones: **M0** foundation · **M1** arrangement · **M2** sound (VST3, built-ins, mixer) · **M3** ears · **M4** recording, automation, versioning, export.

**P2**: phase 2 (PRD section 9), conventions in `docs/decisions/phase-2-plan.md`.

Conventions for M1–M4 tasks (ADR-021): positions and lengths are in beats (quarter notes, `number`, 0 = song start); every
command lives in `schema/commands/` with handler, undo test (if undoable) and RPC exposure; MCP tools follow
from `mcp: true`; UI tasks only call existing commands and are verified with Playwright against a headless engine.
