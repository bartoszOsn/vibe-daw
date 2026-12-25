---
name: run-tests
description: Commands to build Vibe DAW and run each test level (C++ unit, golden renders, RPC/MCP, UI Playwright, task archive validation) and how to read failures. Use before reporting work as done or when verifying.
---

# Build and test

Run from the task worktree root, after `export CPM_SOURCE_CACHE=$HOME/.cache/CPM` (shared dependency downloads).
Compiled objects are shared between worktrees through ccache, so a clean build in a new worktree compiles only what
differs.

| Level | Command |
|---|---|
| Configure + build (Linux) | `cmake --preset linux-debug && cmake --build --preset linux-debug -j` |
| C++ unit + golden renders | `ctest --preset linux-debug --output-on-failure` |
| Single C++ test | `ctest --preset linux-debug -R "<name regex>" --output-on-failure` |
| JS/TS deps | `pnpm install --frozen-lockfile` |
| RPC/MCP integration | `pnpm --filter mcp-server test` |
| UI (Playwright) | `pnpm --filter ui test:e2e` (screenshots in `ui/test-results/`) |
| Type check | `pnpm -r typecheck` |
| Desktop app, staging or production (T-221) | Windows: `cmake --preset windows-ninja-staging && cmake --build --preset windows-ninja-staging` (or `-production`). Linux: `cmake --preset linux-release -DVIBE_BUILD_APP=ON -DVIBE_BUILD_TESTS=OFF -DVIBE_CHANNEL=staging`, then `xvfb-run "<app>" --smoke-test=devtools`; README "Desktop app" |
| Task archive + hooks | `python3 scripts/backlog.py validate && scripts/hooks/selftest.sh` |

## Rules
- "All C++ tests" means `ctest --preset linux-debug`: running `bin/vibe-tests` alone misses `vibe-schema-tests`, the codegen
  and the process-level tests.
- Full suite before a task is verified; targeted tests while iterating. CI runs the full suite on Linux and Windows for
  every pushed task branch.
- Another developer or tester may be using the same 4 cores. If a timing test fails, check the load (`uptime`) and re-run it
  alone before you draw conclusions; report both results.
- Repeating a flaky or timing-sensitive test: `ctest ... --repeat until-fail:10`. On Windows and macOS: manual CI dispatch
  with `repeat`.
- After a failure, re-run only the failing tests while fixing, then the full suite once at the end.
- Golden files change only with `VIBE_UPDATE_GOLDENS=1` and an explanation in the report.
- Never mark flaky tests as skipped. Report flakiness with the failing seed/output.
- Looking at UI screenshots: open the PNG with the Read tool and describe what you see.

## Reading failures
- Report the failing test name, the assertion, expected vs actual, and the first relevant stack frame.
- Build errors: report the first error, not the cascade.
