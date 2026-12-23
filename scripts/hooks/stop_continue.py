#!/usr/bin/env python3
"""Stop: keep the orchestrator working while the backlog has ready or in-progress tasks.

Active only for the orchestrator (agent_type == "orchestrator", or the marker file
.claude/state/orchestrator-active exists). Never blocks other sessions.

Escape hatches:
  - create .claude/STOP (the PM or a human can do this) -> orchestrator may stop;
  - loop guard: if nothing changed (same HEAD + same backlog) for 3 consecutive stops, allow stopping.
"""
from __future__ import annotations

import hashlib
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

    backlog_py = root / "scripts" / "backlog.py"
    ready = subprocess.run([sys.executable, str(backlog_py), "ready"], cwd=root, capture_output=True, text=True).stdout.strip()
    status = subprocess.run([sys.executable, str(backlog_py), "status"], cwd=root, capture_output=True, text=True).stdout.strip()
    has_ready = ready and ready != "NO_READY_TASKS"
    has_in_progress = "in_progress:" in status
    if not has_ready and not has_in_progress:
        sys.exit(0)  # nothing left to do: final report and stop are fine

    # Loop guard: detect repeated stops without any progress.
    head = subprocess.run(["git", "rev-parse", "HEAD"], cwd=root, capture_output=True, text=True).stdout.strip()
    backlog_hash = hashlib.sha256(
        b"".join(p.read_bytes() for p in sorted((root / "docs" / "backlog").glob("*.md")))
    ).hexdigest()
    fingerprint = f"{head}:{backlog_hash}"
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
    if guard["count"] > MAX_IDLE_BLOCKS:
        print(
            "Stop allowed by loop guard: no progress across several stops. "
            "Record the reason in docs/PROGRESS.md if you have not.",
            file=sys.stderr,
        )
        sys.exit(0)

    reason = (
        "Do not stop: the backlog still has work. Continue the orchestration loop (skill `orchestrate`) "
        "without asking the PM.\n"
        f"Status: {status}\nReady tasks:\n{ready}\n"
        "If you are truly blocked on every remaining task, mark them blocked/needs_decision with reasons "
        "in docs/PROGRESS.md, commit, and then stop."
    )
    print(json.dumps({"decision": "block", "reason": reason}))


if __name__ == "__main__":
    main()
