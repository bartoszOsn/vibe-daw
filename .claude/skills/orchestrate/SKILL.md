---
name: orchestrate
description: The Vibe DAW orchestration loop - pick ready backlog tasks, delegate implementation, tests, review and verification, integrate and continue. Use when running as the orchestrator.
---

# Orchestration loop

Repeat until Notion has no ready task and none of your team's tasks is `W toku`. Queries, statuses and how to change a
task: `docs/BACKLOG.md`. Only you use Notion; subagents get the task text from you.

## 0. Orient (start of every session)
- Know your team: `team-a` or `team-b` (CLAUDE.md "Two teams"; `team-a` if nobody told you).
- `git switch develop && git pull --ff-only origin develop` (ignore if no remote branch yet).
- Read "Current state" in `docs/PROGRESS.md` and your `docs/progress/team-*.md`; query the ready tasks and those in
  progress, blocked or waiting in Notion.
- Nightly CI: check the last scheduled run once a day
  (`gh api "repos/{owner}/{repo}/actions/workflows/ci.yml/runs?event=schedule&per_page=1"`). A failure is a real finding:
  add a task for it, before new features. Team A does this; team B only if team A is not running.
- Tasks of your team left `W toku` by a previous session: if `.worktrees/T-NNN` is missing, `scripts/worktree.sh create
  T-NNN` restores it from the pushed branch. Resume from step 3 (ask the tester for the current state).
- New answers from the PM in "Questions for PM": apply them, set affected tasks back to `Do zrobienia`.

## 1. Select
- Max 2 developers working at a time per team. A task that only waits for CI, review or verification does not count:
  start the next one meanwhile, but keep at most 3 tasks of your team `W toku`.
- Prefer tasks that unblock others. Avoid tasks likely to touch the same files as any task `W toku`, also those of
  the other team (`Zespół` in Notion).
- For each: `scripts/worktree.sh claim T-NNN <team>` . Refused → the other team was faster;
  select again. Claimed → set `Status` = `W toku` and `Zespół` in Notion, then `scripts/worktree.sh create T-NNN`.

## 2. Implement
- Delegate to `developer` with: task ID, worktree path, the full task text from Notion,
  relevant ARCHITECTURE sections. Two tasks → two `developer` Agent calls in the same message.
- `NEEDS_HELP` → decide (record it) or ask the PM (see 7), or count a failed attempt.

## 3. Test (in parallel with step 4)
- `scripts/worktree.sh sync T-NNN`, then `scripts/worktree.sh push T-NNN`: CI runs the full suite on Linux **and**
  Windows. This is the first full run. Follow it with `scripts/worktree.sh ci T-NNN --wait` as a background command.
- Failures → back to `developer` with the exact failures (same attempt), push again. Up to 2 fix rounds per attempt.
- A test that fails without a connection to the task is still a bug: find the cause or add a task for it. Re-run failed
  jobs at most once, and record the failure in the report.
- CI not available (GitHub outage): do not merge. Keep the task `W toku` and continue with other tasks.

## 4. Review
- Start it right after the push, do not wait for CI. Delegate to `reviewer`. `CHANGES_REQUESTED` → `developer` fixes the blocker/major findings
  (same attempt), then push again for CI and re-review. Up to 2 fix rounds per attempt.

## 5. Verify acceptance
- When review is approved and CI is green, delegate to `tester` for the final verification (full suite included). `Verdict: PASS` with `Review: APPROVE` in
  `docs/reports/T-NNN.md` → step 6.

## 6. Integrate
- Integrate one task at a time. Follow skill `complete-task` (report and CI check, squash merge into develop, update progress, commit, push develop,
  mark done in Notion, remove worktree).

## 7. Failures and blockers
- An attempt fails when, after the allowed fix rounds, tests, review or verification still fail.
  Add 1 to `Próby` in Notion. Before retrying, change the approach (tell the developer
  what failed and why). On the 3rd failure the task becomes `Zablokowane`: add a row to "Blocked tasks" in
  PROGRESS.md (reason, what would unblock it), `scripts/worktree.sh release` and `remove`, commit docs, continue.
- Product/architecture questions: add a row to "Questions for PM" (in Polish), set the task to
  `Czeka na decyzję`, release it, commit docs, continue with other tasks.

## 8. Next
- Update "Now" in your `docs/progress/team-*.md` when you commit a finished task anyway; no commits only for progress.
- After each push to develop, look at its CI run when it finishes (a run that skipped the build for documentation says
  nothing about the code). Red → fix first. Go to step 1.
- When nothing is left: final report in Polish (done, blocked, questions, next step), commit docs, stop.

## Context hygiene
- Keep your own context small: rely on subagent summaries, not full logs.
- The repository and Notion are the memory. Anything a future session needs must be in PROGRESS, DECISIONS or the task.
