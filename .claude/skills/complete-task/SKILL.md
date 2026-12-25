---
name: complete-task
description: Integrate a verified Vibe DAW task into develop - squash merge, update progress, commit, push develop, mark done in Notion, remove worktree. Use only after the report has Review APPROVE and Verdict PASS.
---

# Complete a task

Run from the main checkout on `develop`.

1. Fetch the task from Notion and count its acceptance criteria (the PM may have changed them). Each must be covered by
   the report as written now; if not, go back to the loop.
2. `scripts/worktree.sh merge T-NNN <number of criteria>` (refuses unless the report has PASS for all of them, and without green CI for the current code, updates develop from origin, merges
   develop into the task branch, squash-merges, leaves changes staged). Never pipe it without `set -o pipefail`: a
   hidden failure once produced commits without the code.
   Conflict → send the developer back to resolve in the worktree, then push for CI again; this is not a failed attempt.
3. Update your `docs/progress/team-*.md`: "Now" and one line in the log
   (`- YYYY-MM-DD — T-NNN done: <summary>`). Record any developer assumptions in `docs/decisions/T-NNN.md`.
4. `git add -A && git commit -F <msgfile>` with:
   ```
   feat(T-NNN): <task title, imperative>

   Acceptance verified (docs/reports/T-NNN.md):
   - AC1: <short>
   - AC2: <short>
   ```
   Use `fix`/`test`/`build`/`ci`/`docs` instead of `feat` where it fits.
5. `git push origin develop`. Rejected because the other team pushed: `git pull --no-rebase --no-edit origin develop`, then push
   again. The CI run on develop checks the combination; if it fails, fixing it comes first.
6. In Notion: tick the criteria, set `Status` = `Zrobione`. Only after the push, because the other team starts tasks that
   depend on this one as soon as they see it.
7. `scripts/worktree.sh remove T-NNN`.

Never use `--no-verify`. If the pre-commit hook fails, fix the cause.
