#!/usr/bin/env python3
"""PostToolUse(Edit|Write|MultiEdit): format the edited file if a formatter is available.

Never fails the tool call; formatting is best-effort and silent."""
from __future__ import annotations

import shutil
import subprocess
from pathlib import Path

from common import read_input

CPP = {".cpp", ".cc", ".cxx", ".h", ".hpp", ".hh", ".mm"}
WEB = {".ts", ".tsx", ".js", ".jsx", ".json", ".css", ".scss", ".md", ".yml", ".yaml"}


def find_prettier(start: Path) -> str | None:
    for parent in [start, *start.parents]:
        candidate = parent / "node_modules" / ".bin" / "prettier"
        if candidate.exists():
            return str(candidate)
    return None


def main() -> None:
    data = read_input()
    raw = (data.get("tool_input") or {}).get("file_path")
    if not raw:
        return
    path = Path(raw)
    if not path.exists():
        return
    try:
        if path.suffix in CPP and shutil.which("clang-format"):
            subprocess.run(["clang-format", "-i", "--style=file", str(path)], timeout=30, capture_output=True)
        elif path.suffix in WEB and "docs" not in path.parts:
            prettier = find_prettier(path.parent)
            if prettier:
                subprocess.run([prettier, "--write", "--log-level", "silent", str(path)], timeout=30, capture_output=True)
    except Exception:  # noqa: BLE001 - best effort
        pass


if __name__ == "__main__":
    main()
