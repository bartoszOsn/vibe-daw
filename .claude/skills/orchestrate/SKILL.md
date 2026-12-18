---
name: orchestrate
description: The Vibe DAW orchestration loop - pick ready backlog tasks, delegate implementation, tests, review and verification, integrate and continue. Use when running as the orchestrator.
---

# Orchestration loop

Repeat until `scripts/backlog.py ready` prints `NO_READY_TASKS` and nothing is `in_progress`.

## 0. Orient (start of every session)
- `git switch develop && git pull --ff-only origin develop` (ignore if no remote branch yet).
- Read "Current state" in `docs/PROGRESS.md`; run `python3 scripts/backlog.py status` and `ready`.
- Tasks left `in_progress` by a previous session: if `.worktrees/T-NNN` exists, resume it from step 3
  (ask the tester for the current state); otherwise set it back to `todo`.
- New answers from the PM in "Questions for PM": apply them, set affected tasks back to `todo`.

## 1. Select
- Take ready tasks in file order (earlier milestones first). Max 2 concurrently.
- Run two tasks in parallel only if they are unlikely to touch the same files; otherwise run one.
- For each: `python3 scripts/backlog.py set T-NNN in_progress`, commit it on develop (`chore(T-NNN): start`, ADR-010),
  then `scripts/worktree.sh create T-NNN`.

## 2. Implement
- Delegate to `developer` with: task ID, worktree path, `scripts/backlog.py show T-NNN` output,
  relevant ARCHITECTURE sections. Two tasks → two `developer` Agent calls in the same message.
- `NEEDS_HELP` → decide (record it) or ask the PM (see 7), or count a failed attempt.

## 3. Test
- Delegate to `tester` for a first run of the full suite. Failures → back to `developer` with the exact
  failures (same attempt). Up to 2 fix rounds per attempt.

## 4. Review
- Delegate to `reviewer`. `CHANGES_REQUESTED` → `developer` fixes the blocker/major findings
  (same attempt), then re-test and re-review. Up to 2 fix rounds per attempt.

## 5. Verify acceptance
- Delegate to `tester` for the final verification. `Verdict: PASS` with `Review: APPROVE` in
  `docs/reports/T-NNN.md` → step 6.

## 6. Integrate
- Follow skill `complete-task` (squash merge into develop, mark done, update PROGRESS, commit, push develop,
  remove worktree).

## 7. Failures and blockers
- An attempt fails when, after the allowed fix rounds, tests, review or verification still fail.
  Run `python3 scripts/backlog.py attempt T-NNN`. Before retrying, change the approach (tell the developer
  what failed and why). On the 3rd failure the task becomes `blocked`: add a row to "Blocked tasks" in
  PROGRESS.md (reason, what would unblock it), remove the worktree, commit docs, continue.
- Product/architecture questions: add a row to "Questions for PM" (in Polish), set the task to
  `needs_decision`, commit docs, continue with other tasks.

## 8. Next
- Update "Current state" in PROGRESS.md whenever a task changes state. Go to step 1.
- When nothing is left: final report in Polish (done, blocked, questions, next step), commit docs, stop.

## Context hygiene
- Keep your own context small: rely on subagent summaries, not full logs.
- The repository is the memory. Anything a future session needs must be in PROGRESS/DECISIONS/BACKLOG.
