#!/usr/bin/env python3
"""Decide whether a CI run needs the build and test jobs, and the staging app (T-221).

Usage: docs_only.py <base> <head>

Compares the files changed between <base> and <head> (merge base) and prints `code=true` or `code=false` for
$GITHUB_OUTPUT. `code=false` only if every changed file is documentation that no build or test step reads: docs/**,
.claude/** and Markdown files in the repository root. Anything unexpected (unknown base, no changed files) means
`code=true`, so a doubt never skips a test. Also prints `app=true` if a file was changed that decides how the desktop app
is built and packed (or `app=false`): then the staging app is built on a task branch, too.
"""
from __future__ import annotations

import subprocess
import sys


def is_doc(path: str) -> bool:
    return path.startswith(("docs/", ".claude/")) or ("/" not in path and path.endswith(".md"))


def needs_build(paths: list[str]) -> bool:
    return not paths or any(not is_doc(p) for p in paths)


def touches_app(paths: list[str]) -> bool:
    prefixes = ("app/", "cmake/", "scripts/ci/", ".github/workflows/")
    return not paths or any(p.startswith(prefixes) or p in ("CMakeLists.txt", "CMakePresets.json") for p in paths)


def changed_files(base: str, head: str) -> list[str]:
    # --no-renames lists both sides of a move, so moving code into docs/ still counts as a code change.
    result = subprocess.run(
        ["git", "diff", "--name-only", "--no-renames", f"{base}...{head}"], capture_output=True, text=True, check=False
    )
    if result.returncode != 0:
        print(result.stderr.strip(), file=sys.stderr)
        return []
    return result.stdout.splitlines()


def main(argv: list[str]) -> int:
    if len(argv) != 2:
        print(__doc__, file=sys.stderr)
        return 2
    paths = changed_files(*argv)
    print("Changed files:\n  " + "\n  ".join(paths or ["(none or unknown)"]), file=sys.stderr)
    print(f"code={'true' if needs_build(paths) else 'false'}")
    print(f"app={'true' if touches_app(paths) else 'false'}")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
