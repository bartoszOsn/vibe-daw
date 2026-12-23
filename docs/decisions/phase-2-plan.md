# Phase 2 plan

## ADR phase2-1: Backlog and conventions for phase 2
- Date: 2026-12-23 · PM approval: no (autonomous; the scope itself is PRD section 9)
- Context: PRD section 9 had to be split into tasks for two teams that work at the same time.
- Decision: 70 new tasks T-119 to T-188, plus T-111, T-115 and T-118. Engine commands come first, UI tasks only call
  existing commands. The last tasks are T-186 to T-188 (MCP scenario, real-AI scenario, stability).

### Conventions for every phase 2 task (part of the acceptance, do not repeat them in the task)
- New project state: undo test, save/open round trip, shown in `project.get`, covered by `version.diff`, and older project
  files open unchanged.
- New commands: `mcp: true`, schema descriptions written for an agent that sees only them. Continuous controls take
  `gesture` (ADR-087). Several objects at once = one undo step.
- Audio: existing goldens stay unchanged unless the task says otherwise.
- UI: Playwright against a real engine, with a screenshot looked at by the developer and the reviewer. Shared components
  before new ones. New styles go in a CSS file next to the component, not in `ui/src/styles.css` (merge conflicts).
- ADRs of a task go to `docs/decisions/T-NNN.md`.

### Suggested split, so the teams rarely touch the same files
| Area | Tasks | First choice |
|---|---|---|
| Clips, warp | T-119 to T-121, T-132 to T-135, T-158, T-178 | team A |
| Tracks, groups, sidechain, racks | T-122 to T-124, T-136 to T-143, T-159, T-160, T-177, T-183, T-184 | team A |
| Recording, transport and stability | T-111, T-115, T-118, T-185, T-189, T-190 | team A |
| Device parameters, panels, synth, drum synth, sampler | T-126 to T-128, T-144 to T-147, T-161 to T-169 | team B |
| Piano roll, live notes | T-125, T-156, T-170, T-172 to T-176 | team B |
| Samples, ears | T-148 to T-151, T-171 | team B |
| Harmony, sections, automation, menus | T-129 to T-131, T-152 to T-155, T-157, T-179 to T-182 | whoever is free |
| Finish | T-186 to T-188 and the PM handoff | team A |

It is a preference, not a lock: a team without a ready task in its areas takes any ready task. Within one area run tasks one
after another when they change the same file, above all the piano roll (T-172 to T-176) and the track model
(T-122 to T-124).

### Assumptions
- Order inside a team: tasks with many dependents first (T-122, T-119, T-126, T-125, T-127, T-137), risky ones early
  (T-132 warp, T-137 racks).
- T-111 (rare freezes in the desktop app) is included at low priority, because PRD section 8 asks for stable playback.
- T-137 decides the rack and multi-output design by prototype before any of T-138 to T-143 starts.
- "Rubber Band" (GPL) is allowed under CLAUDE.md rule 7 if T-132 finds it better than SoundTouch.
- Consequence: the PM sees phase 2 only at the end, so T-188 replaces his interim tests.
