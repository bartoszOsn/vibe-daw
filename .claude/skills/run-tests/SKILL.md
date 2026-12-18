---
name: run-tests
description: Commands to build Vibe DAW and run each test level (C++ unit, golden renders, RPC/MCP, UI Playwright, backlog validation) and how to read failures. Use before reporting work as done or when verifying.
---

# Build and test

Run from the task worktree root. Commands below become valid as milestone M0 tasks land; if a level does
not exist yet, say so in your report instead of skipping silently.

| Level | Command |
|---|---|
| Configure + build (Linux) | `cmake --preset linux-debug && cmake --build --preset linux-debug -j` |
| C++ unit + golden renders | `ctest --preset linux-debug --output-on-failure` |
| Single C++ test | `ctest --preset linux-debug -R "<name regex>" --output-on-failure` |
| JS/TS deps | `pnpm install --frozen-lockfile` |
| RPC/MCP integration | `pnpm --filter mcp-server test` |
| UI (Playwright) | `pnpm --filter ui test:e2e` (screenshots in `ui/test-results/`) |
| Type check | `pnpm -r typecheck` |
| Backlog + hooks | `python3 scripts/backlog.py validate && scripts/hooks/selftest.sh` |

## Rules
- Full suite before a task is verified; targeted tests while iterating.
- After a failure, re-run only the failing tests while fixing, then the full suite once at the end.
- Golden files change only with `VIBE_UPDATE_GOLDENS=1` and an explanation in the report.
- Never mark flaky tests as skipped. Report flakiness with the failing seed/output.
- Looking at UI screenshots: open the PNG with the Read tool and describe what you see.

## Reading failures
- Report the failing test name, the assertion, expected vs actual, and the first relevant stack frame.
- Build errors: report the first error, not the cascade.
