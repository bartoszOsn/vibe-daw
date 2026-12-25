#!/usr/bin/env python3
"""Stop: keep the orchestrator working while tasks are in progress, and make it check Notion for ready ones.

Hooks cannot read Notion, where the tasks live. A task in progress is a worktree `.worktrees/T-NNN`; without one the
hook blocks once, so the orchestrator checks the ready tasks before it stops.

Active only for the orchestrator (agent_type == "orchestrator", or the marker file
.claude/state/orchestrator-active exists). Never blocks other sessions.

Escape hatches:
  - create .claude/STOP (the PM or a human can do this) -> orchestrator may stop;
  - loop guard: if nothing changed (same HEAD + same worktrees) for 3 consecutive stops, allow stopping.
"""
from __future__ import annotations

import json
import subprocess
import sys

from common import main_repo_root, project_dir, read_input

MAX_IDLE_BLOCKS = 3


def main() -> None:
    data = read_input()
    root = main_repo_root(project_dir(data))
    state_dir = root / ".claude" / "state"
    is_orchestrator = data.get("agent_type") == "orchestrator" or (state_dir / "orchestrator-active").exists()
    if not is_orchestrator:
        sys.exit(0)
    if (root / ".claude" / "STOP").exists():
        sys.exit(0)

    in_progress = sorted(p.name for p in (root / ".worktrees").glob("T-*"))

    # Loop guard: detect repeated stops without any progress.
    heads = [
        subprocess.run(["git", "rev-parse", "HEAD"], cwd=path, capture_output=True, text=True).stdout.strip()
        for path in [root, *(root / ".worktrees" / name for name in in_progress)]
    ]
    fingerprint = ":".join(heads + in_progress)
    state_dir.mkdir(parents=True, exist_ok=True)
    guard_file = state_dir / "stop-guard.json"
    guard = {"fingerprint": "", "count": 0}
    if guard_file.exists():
        try:
            guard = json.loads(guard_file.read_text())
        except json.JSONDecodeError:
            pass
    guard["count"] = guard["count"] + 1 if guard.get("fingerprint") == fingerprint else 1
    guard["fingerprint"] = fingerprint
    guard_file.write_text(json.dumps(guard))
    if guard["count"] > (MAX_IDLE_BLOCKS if in_progress else 1):
        print(
            "Stop allowed by loop guard: no progress since the last stop. "
            "Record the reason in docs/PROGRESS.md if you have not.",
            file=sys.stderr,
        )
        sys.exit(0)

    work = f"Tasks in progress here: {', '.join(in_progress)}.\n" if in_progress else ""
    reason = (
        f"Do not stop yet. {work}Check the ready tasks in Notion (query in docs/BACKLOG.md). If there is a ready task "
        "or one in progress, continue the orchestration loop (skill `orchestrate`) without asking the PM.\n"
        "If nothing is left, or you are truly blocked on every remaining task, set the statuses in Notion, write the "
        "reasons in docs/PROGRESS.md, commit, and then stop."
    )
    print(json.dumps({"decision": "block", "reason": reason}))


if __name__ == "__main__":
    main()
