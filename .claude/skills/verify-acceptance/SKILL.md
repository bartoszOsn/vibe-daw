---
name: verify-acceptance
description: How the tester verifies each acceptance criterion of a Vibe DAW task with concrete evidence and writes the verification section of docs/reports/T-NNN.md. Use for final verification before a task can be marked done.
---

# Verify acceptance criteria

1. Take the criteria from the task text in your prompt (tasks live in Notion, which you cannot read). If it is missing, ask
   the orchestrator for it; do not reconstruct it from the code.
2. For each criterion, obtain evidence yourself (do not trust the developer's summary):
   - test-based: run the named test and see it pass; check that it actually asserts the criterion;
   - command-based: run the command, copy the relevant output lines;
   - UI-based: Playwright test + screenshot path; open the screenshot and describe it;
   - CI-based: GitHub Actions run URL (`gh api repos/{owner}/{repo}/actions/runs?branch=...`);
   - manual-by-PM criteria: mark `PASS (deferred to PM)` only if the task text says it does not block done.
3. Mutation sanity check for at least one criterion: break the behaviour briefly (or reason precisely about
   it) and confirm the test fails; revert the change.
4. Run the full suite once (skill `run-tests`).
5. Write the Verification section in `docs/reports/T-NNN.md` following `docs/reports/TEMPLATE.md`:
   - `Verdict: PASS` only if every row is `PASS` and the full suite is green, else `Verdict: FAIL`.
   - Each row: `| ACn | PASS | <evidence> |` or `| ACn | FAIL | <what failed> |`.
   `scripts/worktree.sh merge` parses these exact formats.
