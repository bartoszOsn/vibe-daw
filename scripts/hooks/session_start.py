#!/usr/bin/env python3
"""SessionStart: inject the current project state so any new session can resume from the repo alone."""
from __future__ import annotations

import json
import re
import subprocess
import sys

from common import current_branch, main_repo_root, project_dir, read_input


def run(args: list[str], cwd) -> str:
    try:
        r = subprocess.run(args, cwd=cwd, capture_output=True, text=True, timeout=20)
        return (r.stdout + r.stderr).strip()
    except Exception as e:  # noqa: BLE001 - hook must never crash the session
        return f"(failed: {e})"


def main() -> None:
    data = read_input()
    root = main_repo_root(project_dir(data))
    progress = root / "docs" / "PROGRESS.md"
    state = "(docs/PROGRESS.md missing)"
    if progress.exists():
        text = progress.read_text(encoding="utf-8")
        m = re.search(r"<!-- current-state:start -->(.*?)<!-- current-state:end -->", text, re.S)
        state = m.group(1).strip() if m else text[:1500]
    backlog = root / "scripts" / "backlog.py"
    status = run([sys.executable, str(backlog), "status"], root)
    ready = run([sys.executable, str(backlog), "ready"], root)
    worktrees = run(["git", "worktree", "list"], root)
    branch = current_branch(root)

    context = f"""Vibe DAW — state injected by SessionStart hook ({data.get('source', 'startup')}).
Branch of main checkout: {branch}

Current state (docs/PROGRESS.md):
{state}

Backlog status: {status}
Ready tasks:
{ready}

Worktrees:
{worktrees}

Resume per CLAUDE.md "Resuming work". The repository is the only memory; previous conversations are not available."""
    print(json.dumps({"hookSpecificOutput": {"hookEventName": "SessionStart", "additionalContext": context}}))


if __name__ == "__main__":
    main()
