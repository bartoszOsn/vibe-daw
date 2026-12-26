# Backlog

Tasks live in Notion since 2026-12-25: [Projekty → Vibe DAW](https://app.notion.com/p/4419245024ec816b8bf1f77a7edbd34f),
database „Zadania”, data source `collection://44192450-24ec-81e2-9283-000b8c0639ff`. Notion is the only source of
truth for statuses, descriptions and acceptance criteria. `docs/backlog/` is a frozen archive of the tasks finished
before the move; reports, decisions and progress files stay in the repository.

Only the orchestrator reads and writes Notion (tools `mcp__Notion__*`). Developer, reviewer and tester get the task text
in their prompt. Hooks, scripts and CI cannot reach Notion.

## Properties

| Property | Meaning |
|---|---|
| `Zadanie` | Title: `T-NNN: <title>` |
| `Nr` | Number given by Notion; `Nr` 223 is T-223. Never reused |
| `Typ` | `Bug`: something works wrongly, including a flaky or failing test. `Story`: a new feature, an improvement or technical work |
| `Status` | `Do zrobienia` (todo), `W toku` (in progress), `Czeka na decyzję` (needs a PM decision), `Zablokowane` (blocked), `Zrobione` (done) |
| `Zespół` | `team-a` or `team-b`, set by the team that claimed the task |
| `Próby` | Failed attempts; the 3rd one means `Zablokowane` |
| `Zależy od` / `Odblokowuje` | Dependencies, both directions |
| `Gotowe do wzięcia` | Computed: `Do zrobienia` and every dependency is `Zrobione` |
| `Faza`, `Obszar`, `Warstwa` | Phase (`P2` now), area, layers the task touches (so two teams can avoid collisions) |
| `Archiwum` | Finished before the move; its description is in `docs/backlog/` |

The page body has the description and the heading `Kryteria akceptacji` with to-dos `ACn: <measurable criterion>
(<how verified>)`, numbered from AC1 without gaps. Task text is in English, like the code.

## Queries (`notion-query-data-sources`)

Use the `rows` mode; SQL has a limit shared by the whole workspace. Ready tasks:

```json
{"data": {"mode": "rows", "data_source_url": "collection://44192450-24ec-81e2-9283-000b8c0639ff",
  "filter": {"type": "group", "operator": "and", "filters": [
    {"type": "property", "property": "Gotowe do wzięcia", "propertyType": "formula",
     "resultFilter": {"type": "property", "property": "Gotowe do wzięcia", "propertyType": "checkbox",
       "operator": "checkbox_is", "value": {"type": "exact", "value": true}}}]},
  "filter_properties": ["Nr", "Zadanie", "Obszar", "Warstwa", "Odblokowuje"], "limit": 100}}
```

Tasks in progress, blocked or waiting: the same with this filter list and `"operator": "or"`, one entry per status:
`{"type": "property", "property": "Status", "propertyType": "status", "operator": "status_is", "value": {"type":
"is_option", "value": "W toku"}}`. One task: `notion-fetch` with its page URL from a query.

## Changing a task

- **Claim**: first `scripts/worktree.sh claim T-NNN <team>`, and only if it succeeds set `Status` = `W toku` and
  `Zespół` in Notion. The claim is a commit pushed to `task/T-NNN`: git lets only one team win, Notion cannot do that.
  Never start a task on the strength of the Notion status alone.
- **Give back**: `scripts/worktree.sh release T-NNN <team>`, then the new status in Notion and an empty `Zespół`. A
  blocked task or one that waits for a decision is released too, so either team can take it later.
- **Failed attempt**: `Próby` + 1; at 3 also `Status` = `Zablokowane`.
- **Done**: only after the merge is pushed to `develop`: tick the criteria, set `Status` = `Zrobione`.
  `scripts/worktree.sh merge T-NNN <number of criteria>` refuses without a report in which all of them are PASS.
- **New task**: create a page in the database with `Zadanie`, `Typ`, `Status`, `Faza`, `Obszar`, `Warstwa`, `Zależy od`,
  the body and the page `icon` of its type: `icons/bug_red` for a Bug, `icons/bookmark_green` for a Story. The PM tells the
  types apart by this icon; Notion does not link it to `Typ`, so whoever changes one changes the other.
  Read the `Nr` that Notion gave it, then put `T-<Nr>: ` in front of the title. Two teams never get the same number.
- Keep `Zależy od` minimal and true. Never lower an acceptance criterion.
- The PM can edit tasks at any time: fetch the page again right before delegating and before the final verification.

## When Notion does not answer

Finish the tasks you have already claimed. Write each status change you could not make to "Now" in your
`docs/progress/team-*.md` and make it when Notion is back. Do not claim new tasks meanwhile, and never fall back to task files in the repository.

## Conventions

MVP milestones: **M0** foundation · **M1** arrangement · **M2** sound (VST3, built-ins, mixer) · **M3** ears · **M4** recording, automation, versioning, export.

**P2**: phase 2 (PRD section 9), conventions in `docs/decisions/phase-2-plan.md`.

Conventions for M1–M4 tasks (ADR-021): positions and lengths are in beats (quarter notes, `number`, 0 = song start); every
command lives in `schema/commands/` with handler, undo test (if undoable) and RPC exposure; MCP tools follow
from `mcp: true`; UI tasks only call existing commands and are verified with Playwright against a headless engine.
