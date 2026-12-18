---
name: code-review-checklist
description: Checklist and severity rules for reviewing Vibe DAW changes - correctness, architecture, realtime audio safety, tests, security. Use when reviewing a task diff.
---

# Code review checklist

## Severity
- **blocker**: wrong behaviour, crash, data loss, audio-thread violation, security hole, AC not met, test weakened.
- **major**: architecture violation, missing tests for a criterion, race condition, leak, unhandled error path.
- **minor**: naming, readability, small duplication. Minor findings never block approval.

## Check
1. **Correctness**: does the code do what each acceptance criterion says? Edge cases (empty project, zero-length clips, tempo changes, invalid ids)?
2. **Command layer**: every state change goes through a command; undo works; schema updated; RPC/MCP exposure consistent.
3. **Realtime audio**: nothing on the audio thread allocates, locks, logs, does I/O or throws.
4. **Threading**: shared state protected; message thread vs audio thread respected; no data races.
5. **Errors**: structured errors returned to callers; engine never crashes on bad input from RPC/MCP.
6. **Tests**: each AC covered; tests would fail without the change; no skipped/disabled/weakened tests; goldens changed only with reason.
7. **Security**: RPC bound to loopback; no shell injection; file paths validated.
8. **Scope**: changes limited to the task; no unrelated refactors; no secrets; licenses of new deps GPLv3-compatible.
9. **Readability**: names, small functions, comments explain *why*.

Report only concrete findings with file:line. Do not restate what the code does.
