#!/usr/bin/env python3
"""PreToolUse(Edit|Write|MultiEdit|NotebookEdit): protect PM-owned and infrastructure files,
and keep each agent role inside the paths it may write."""
from __future__ import annotations

import os
from pathlib import Path

from common import allow, deny, read_input

# Paths relative to a checkout root (main checkout or any worktree).
PROTECTED = {
    "docs/PRD.md": "docs/PRD.md belongs to the PM. Propose changes under 'Questions for PM' in docs/PROGRESS.md.",
    ".claude/settings.json": "Hook and permission settings change only with PM approval.",
    "scripts/hooks/": "Hook scripts change only with PM approval.",
    "scripts/githooks/": "Git hooks change only with PM approval.",
}

# Role -> allowed path prefixes (None = unrestricted apart from PROTECTED).
ROLE_WRITE_SCOPE = {
    "orchestrator": ("docs/", ".claude/state/", "CLAUDE.md"),
    "reviewer": ("docs/reports/",),
    "tester": ("docs/reports/", "tests/acceptance/", "tests/goldens/"),
    "developer": None,
}


def relative_to_checkout(path: Path) -> str | None:
    """Path relative to the checkout containing it (handles .worktrees/T-NNN/...)."""
    parts = path.parts
    if ".worktrees" in parts:
        i = parts.index(".worktrees")
        return "/".join(parts[i + 2 :])
    root = Path(os.environ.get("CLAUDE_PROJECT_DIR", "")).resolve() if os.environ.get("CLAUDE_PROJECT_DIR") else None
    if root:
        try:
            return path.relative_to(root).as_posix()
        except ValueError:
            return None
    return None


def main() -> None:
    data = read_input()
    tool_input = data.get("tool_input") or {}
    raw = tool_input.get("file_path") or tool_input.get("notebook_path")
    if not raw:
        allow()
    path = Path(raw)
    if not path.is_absolute():
        path = Path(data.get("cwd") or ".") / path
    rel = relative_to_checkout(path.resolve())
    if rel is None:
        allow()  # outside the repository (e.g. scratch files)

    if os.environ.get("VIBE_ALLOW_INFRA_EDIT") != "1":
        for prefix, reason in PROTECTED.items():
            if rel == prefix or (prefix.endswith("/") and rel.startswith(prefix)):
                deny(f"Blocked by project rule: {reason}")

    role = data.get("agent_type") or ""
    scope = ROLE_WRITE_SCOPE.get(role)
    if scope and not any(rel == p or rel.startswith(p) for p in scope):
        deny(f"Blocked by project rule: role '{role}' may only write to {', '.join(scope)} (tried {rel}).")
    allow()


if __name__ == "__main__":
    main()
