#!/usr/bin/env python3
"""Check the user manual (docs/manual): links, headings and pictures.

Reports links to files or headings that do not exist, pictures that are missing or not used, and pages that the start page
does not link to. Exits with 1 if there is a problem.
"""
from __future__ import annotations

import re
import sys
from pathlib import Path

MANUAL = Path(__file__).resolve().parent.parent / "docs" / "manual"
LINK = re.compile(r"!?\[[^\]]*\]\(([^)\s]+)\)")


def without_code(text: str) -> str:
    return re.sub(r"```.*?```", "", text, flags=re.S)


def anchors(text: str) -> set[str]:
    """The anchors GitHub gives to the headings of a page."""
    headings = re.findall(r"^#+ (.+)$", without_code(text), flags=re.M)
    return {re.sub(r"[^\w\- ]", "", heading.lower()).strip().replace(" ", "-") for heading in headings}


def main() -> int:
    pages = {path: path.read_text(encoding="utf-8") for path in sorted(MANUAL.glob("*.md"))}
    problems: list[str] = []
    used: set[Path] = set()
    for page, text in pages.items():
        for target in LINK.findall(without_code(text)):
            if re.match(r"[a-z]+:", target):
                continue
            name, _, anchor = target.partition("#")
            path = (page.parent / name).resolve() if name else page
            used.add(path)
            if not path.exists():
                problems.append(f"{page.name}: {target} does not exist")
            elif anchor and anchor not in anchors(pages.get(path, "")):
                problems.append(f"{page.name}: {target} has no such heading")
    for picture in sorted((MANUAL / "images").glob("*")):
        if picture not in used:
            problems.append(f"images/{picture.name} is not used")
    start = pages[MANUAL / "README.md"]
    for page in pages:
        if page.name not in ("README.md", "MAINTAINING.md") and f"({page.name})" not in start:
            problems.append(f"README.md does not link to {page.name}")
    print("\n".join(problems) or f"The manual is fine: {len(pages)} pages.")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
