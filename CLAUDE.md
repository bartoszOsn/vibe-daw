# Vibe DAW — project instructions

Vibe DAW is an Ableton-style desktop DAW (Arrangement View only) that an AI agent can
operate completely through an MCP server, including "ears" (audio analysis). Licensed GPLv3.

Read these before doing anything:

| File | Purpose | Who edits |
|---|---|---|
| `docs/PRD.md` | Product requirements (Polish). Source of truth for *what*. | PM only (hook-protected) |
| `docs/ARCHITECTURE.md` | Technical architecture. Source of truth for *how*. | Orchestrator, after an ADR |
| Notion „Zadania” (link and rules: `docs/BACKLOG.md`) | Tasks: status, team, dependencies, acceptance criteria | Orchestrator, PM |
| `docs/backlog/T-XXX.md` | Archive of tasks finished before the move to Notion | Nobody |
| `docs/PROGRESS.md` | Project phase, PM questions, blocked tasks | Orchestrator |
| `docs/progress/team-*.md` | What each team is doing now, and its log | Orchestrator of that team |
| `docs/DECISIONS.md`, `docs/decisions/T-XXX.md` | ADRs up to ADR-121; newer decisions, one file per task | Orchestrator |
| `docs/reports/T-XXX.md` | Review + verification report per task | Reviewer, Tester |

## Resuming work (any new session)

The repository and the tasks in Notion are the only memory. A new session must be able to continue from them alone.

1. Read `docs/PROGRESS.md` → section "Current state", then your team's file in `docs/progress/`.
2. Query the tasks in progress and the ready tasks in Notion (`docs/BACKLOG.md`).
3. Check `git status`, `git worktree list` and the current branch (should be `develop`).
4. Continue with the orchestration loop (skill `orchestrate`).

The `SessionStart` hook injects "Current state" and the worktrees; it cannot read Notion.

## Roles

Defined in `.claude/agents/`. Start the autonomous loop with `scripts/run-orchestrator.sh`
(= `claude --agent orchestrator`).

- **orchestrator** — main session of a team. Plans, delegates, integrates, commits, documents. Never writes product code.
- **developer** — implements one task in its assigned worktree, with tests.
- **reviewer** — independent read-only code review.
- **tester** — builds, runs all tests, verifies each acceptance criterion, writes the verification report.

### Two teams

Up to two orchestrators work at the same time, `team-a` and `team-b`, **each on its own machine** (its own cloud
session or clone). A session is told which team it is; without that it is `team-a`. On one machine never run two
orchestrators: 4 cores carry 2 developers, and the real-time tests fail under more load.

- A task belongs to the team that claimed it: `scripts/worktree.sh claim T-XXX team-a` pushes the claim and
  refuses if the other team was first. Only then set the status and team in Notion.
- Never touch the other team's tasks, task branches or `docs/progress/` file. Shared files (`docs/PROGRESS.md`): small
  edits, pushed at once.

## Hard rules (enforced by hooks where possible)

1. Never push to `main`, never commit on `main`, never force-push, never deploy anything. `main` changes only through a PR that the PM merges.
2. Never edit `docs/PRD.md`. Propose PRD changes under "Questions for PM" in `docs/PROGRESS.md`.
3. Never mark a task `done` unless `docs/reports/T-XXX.md` exists with `Verdict: PASS` and every acceptance criterion marked PASS. `scripts/worktree.sh merge` refuses otherwise.
4. Max 2 developer subagents working in parallel per team, 4 in total (two teams). Parallel tasks always run in separate worktrees.
5. After 3 failed attempts a task becomes `blocked`; record the reason in `docs/PROGRESS.md` and move on to the next independent task.
6. Never skip, disable or weaken a test to get green. Never lower an acceptance criterion; if one is wrong, set the task to `Czeka na decyzję` and explain.
7. Do not add a dependency with a license incompatible with GPLv3, or a paid one, without PM approval.
8. Never merge a task before CI is green on its branch (`scripts/worktree.sh merge` refuses). `develop` stays green; if it turns red, fixing it comes before new tasks.

## When to ask the PM (Bartek)

Ask only about: product scope or priorities, PRD changes, architecture changes beyond `docs/ARCHITECTURE.md`,
new paid or license-sensitive dependencies, merging to `main`. Everything else: decide, then record it in
`docs/decisions/` (skill `record-decision`). Tasks waiting for an answer get status `Czeka na decyzję`;
keep working on others.

**Language:** talk to the PM in Polish (questions, reports, summaries). Code, identifiers, file names,
commit messages, task texts and technical docs are in English. `docs/PRD.md` is in Polish.

## Tech stack (details in `docs/ARCHITECTURE.md`)

- Engine: C++20, JUCE 8, Tracktion Engine, CMake + CPM, Catch2.
- UI: React + TypeScript (Vite) rendered in a native WebView (WebView2 on Windows, WKWebView on macOS). Runs in a plain browser against a real engine for tests (Playwright).
- MCP server: TypeScript, official MCP SDK, stdio transport, talks to the engine over localhost WebSocket JSON-RPC.
- Platforms: Windows (primary), macOS (CI only). Agents develop and test on Linux.

## Architecture invariants

- Every state change goes through the **command layer** (`engine/commands`). UI, MCP and tests call the same commands. No feature may exist only in the UI.
- The audio thread never allocates, locks, logs or does I/O.
- The command schema has one source; UI and MCP types are generated from it.
- The engine runs headless (no window, null/offline audio device) for tests.

## Coding standards

- C++: C++20, `clang-format` (repo `.clang-format`), RAII, no raw `new`/`delete`, `std::unique_ptr` for ownership, no exceptions across the audio thread.
- TypeScript: strict mode, ESLint + Prettier, no `any` without a comment explaining why.
- Tests first where practical. Every task adds or updates tests that cover its acceptance criteria.
- Small, focused changes. One task = one commit on `develop`.

## Git workflow

- Branches: `main` (releases, PM merges), `develop` (integration, orchestrators commit here and push), `task/T-XXX` (temporary, inside `.worktrees/T-XXX`, pushed for CI).
- Worktrees: `scripts/worktree.sh claim|release|create|sync|push|ci|merge|remove T-XXX` (always branches from `develop`).
- Commit message: `<type>(T-XXX): <summary>` where type ∈ feat, fix, test, refactor, docs, build, ci, chore. Body lists acceptance criteria verified.
- Install git hooks once per clone: `scripts/setup.sh`.

## Build and test commands

See skill `run-tests`.

CI (`.github/workflows/ci.yml`): pushes to `develop` and `task/**` and PRs build and test on Linux and Windows;
documentation-only changes skip the build. Every night `develop` also runs on macOS and repeats the timing-sensitive
tests 10 times.
