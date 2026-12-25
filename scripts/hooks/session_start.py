#!/usr/bin/env python3
"""SessionStart: inject the current project state so any new session can resume (tasks: Notion)."""
from __future__ import annotations

import json
import re
import subprocess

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
    worktrees = run(["git", "worktree", "list"], root)
    branch = current_branch(root)

    context = f"""Vibe DAW — state injected by SessionStart hook ({data.get('source', 'startup')}).
Branch of main checkout: {branch}

Current state (docs/PROGRESS.md):
{state}

Tasks and their statuses are in Notion, not in this repository. Query them as docs/BACKLOG.md describes.

Worktrees:
{worktrees}

Resume per CLAUDE.md "Resuming work". The repository and the Notion backlog are the only memory; previous conversations are not available."""
    print(json.dumps({"hookSpecificOutput": {"hookEventName": "SessionStart", "additionalContext": context}}))


if __name__ == "__main__":
    main()
