#!/usr/bin/env python3
"""PreToolUse(Bash): block pushes to main, force pushes, commits on main, merges and deploys."""
from __future__ import annotations

import re
import shlex
from pathlib import Path

from common import allow, current_branch, deny, read_input

PROTECTED = {"main", "master"}

DEPLOY_PATTERNS = [
    (r"\bgh\s+pr\s+merge\b", "Merging PRs is the PM's decision."),
    (r"\bgh\s+api\b.*\/pulls\/\d+\/merge\b", "Merging PRs is the PM's decision."),
    (r"\bgh\s+release\s+create\b", "Releases need PM approval."),
    (r"\b(npm|pnpm|yarn)\s+publish\b", "Publishing packages needs PM approval."),
    (r"\bgit\s+branch\s+(-D|-d|--delete)\s+(main|master|develop)\b", "Protected branches cannot be deleted."),
    (r"\brm\s+-[a-zA-Z]*r[a-zA-Z]*f?\s+(\S*/)?\.git(\s|$)", "Deleting .git is not allowed."),
    (r"--no-verify\b", "Skipping git hooks (--no-verify) is not allowed."),
]


def split_commands(command: str) -> list[list[str]]:
    parts = re.split(r"&&|\|\||;|\n|\|", command)
    result = []
    for p in parts:
        try:
            tokens = shlex.split(p)
        except ValueError:
            tokens = p.split()
        if tokens:
            result.append(tokens)
    return result


def git_subcommand(tokens: list[str]) -> tuple[str, list[str], str | None]:
    """Return (subcommand, args, -C path) for a git invocation, else ("", [], None)."""
    if not tokens or Path(tokens[0]).name != "git":
        return "", [], None
    i, cpath = 1, None
    while i < len(tokens) and tokens[i].startswith("-"):
        if tokens[i] == "-C" and i + 1 < len(tokens):
            cpath = tokens[i + 1]
            i += 2
            continue
        if tokens[i] == "-c" and i + 1 < len(tokens):
            i += 2
            continue
        i += 1
    if i >= len(tokens):
        return "", [], cpath
    return tokens[i], tokens[i + 1 :], cpath


def check_push(args: list[str], repo: Path) -> str | None:
    for a in args:
        if a in ("-f", "--force", "--mirror", "--delete", "-d") or a.startswith("--force"):
            return f"Force/mirror/delete pushes are not allowed ({a})."
    positional = [a for a in args if not a.startswith("-")]
    refspecs = positional[1:]  # first positional is the remote
    if not refspecs:
        branch = current_branch(repo)
        if branch in PROTECTED:
            return f"Pushing from branch '{branch}' is not allowed. Push 'develop' or a task branch."
        return None
    for spec in refspecs:
        if spec.startswith("+"):
            return "Force pushes (+refspec) are not allowed."
        target = spec.split(":")[-1]
        target = target.removeprefix("refs/heads/")
        if target in PROTECTED or (target == "HEAD" and current_branch(repo) in PROTECTED):
            return f"Pushing to '{target}' is not allowed without PM approval. Open a PR from develop instead."
    return None


def main() -> None:
    data = read_input()
    command = (data.get("tool_input") or {}).get("command", "")
    if not command:
        allow()
    cwd = Path(data.get("cwd") or ".")

    for pattern, reason in DEPLOY_PATTERNS:
        if re.search(pattern, command):
            deny(f"Blocked by project rule: {reason} See CLAUDE.md 'Hard rules'.")

    for tokens in split_commands(command):
        sub, args, cpath = git_subcommand(tokens)
        if not sub:
            continue
        repo = (cwd / cpath) if cpath else cwd
        if sub == "push":
            reason = check_push(args, repo)
            if reason:
                deny(f"Blocked by project rule: {reason}")
        elif sub == "commit":
            branch = current_branch(repo)
            if branch in PROTECTED:
                deny(f"Blocked by project rule: no commits on '{branch}'. Work on 'develop' or a task branch.")
        elif sub in ("merge", "rebase", "reset", "checkout", "switch"):
            # Only guard actions that would rewrite or move protected branches.
            branch = current_branch(repo)
            if branch in PROTECTED and sub in ("merge", "rebase", "reset"):
                deny(f"Blocked by project rule: '{sub}' on '{branch}' is not allowed.")
    allow()


if __name__ == "__main__":
    main()
