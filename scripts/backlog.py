#!/usr/bin/env python3
"""Reports of finished tasks and the archive in docs/backlog/. Tasks live in Notion (docs/BACKLOG.md).

Usage:
  backlog.py check-done T-223 4     exit 0 if docs/reports/T-223.md allows `done`; 4 = number of acceptance criteria
  backlog.py show T-001             print an archived task (finished before the move to Notion)
  backlog.py validate               the archive: format, dependencies, cycles, done with a PASS report

Exit codes: 0 ok, 1 validation/usage error.
"""
from __future__ import annotations

import contextlib
import io
import os
import re
import sys
from dataclasses import dataclass, field
from pathlib import Path

ROOT = Path(os.environ.get("VIBE_REPO_ROOT", Path(__file__).resolve().parent.parent))
BACKLOG = ROOT / "docs" / "backlog"
REPORTS = ROOT / "docs" / "reports"

FIELDS = ("Status", "Depends", "Attempts", "Milestone", "Description", "Acceptance")

TEAMS = ("team-a", "team-b")

HEADING_RE = re.compile(r"^# (T-\d{3}): (.+)$")
FIELD_RE = re.compile(r"^- (\w+):\s*(.*)$")
AC_RE = re.compile(r"^  - \[( |x)\] (AC\d+): (.+)$")


@dataclass
class Task:
    id: str
    title: str
    path: Path
    lines: list[str]
    fields: dict[str, tuple[int, str]] = field(default_factory=dict)  # name -> (line idx, value)
    acs: list[tuple[int, str, bool, str]] = field(default_factory=list)  # (line idx, id, checked, text)

    @property
    def status(self) -> str:
        return self.fields.get("Status", (-1, ""))[1]

    @property
    def depends(self) -> list[str]:
        raw = self.fields.get("Depends", (-1, "none"))[1].strip()
        if raw in ("", "none"):
            return []
        return [d.strip() for d in raw.split(",") if d.strip()]


def load() -> list[Task]:
    """All tasks in ID order. A file that does not start with `# T-NNN: <title>` is reported by `validate`."""
    tasks: list[Task] = []
    for path in sorted(BACKLOG.glob("*.md")):
        lines = path.read_text(encoding="utf-8").splitlines()
        m = HEADING_RE.match(lines[0]) if lines else None
        task = Task(m.group(1) if m else path.stem, m.group(2).strip() if m else "", path, lines)
        for i, line in enumerate(lines):
            fm = FIELD_RE.match(line)
            if fm and (fm.group(1) in FIELDS or fm.group(1) == "Owner"):
                task.fields[fm.group(1)] = (i, fm.group(2))
                continue
            am = AC_RE.match(line)
            if am:
                task.acs.append((i, am.group(2), am.group(1) == "x", am.group(3)))
        tasks.append(task)
    return tasks


def by_id(tasks: list[Task]) -> dict[str, Task]:
    return {t.id: t for t in tasks}


def report_problems(tid: str, ac_ids: list[str]) -> list[str]:
    """Reasons why task `tid` with these acceptance criteria may not be marked done (empty list = OK)."""
    path = REPORTS / f"{tid}.md"
    if not path.exists():
        return [f"{tid}: missing report {path.relative_to(ROOT)}"]
    text = path.read_text(encoding="utf-8")
    problems = []
    if not re.search(r"^Verdict:\s*PASS\s*$", text, re.M):
        problems.append(f"{tid}: report has no 'Verdict: PASS' line")
    if not re.search(r"^Review:\s*APPROVE\s*$", text, re.M):
        problems.append(f"{tid}: report has no 'Review: APPROVE' line")
    for ac_id in ac_ids:
        if not re.search(rf"^\|\s*{ac_id}\s*\|\s*PASS\b[^|]*\|", text, re.M):
            problems.append(f"{tid}: {ac_id} is not PASS in the report")
    for ac_id in sorted(set(re.findall(r"^\|\s*(AC\d+)\s*\|", text, re.M)) - set(ac_ids)):
        problems.append(f"{tid}: the report has {ac_id}, but the task has only {len(ac_ids)} criteria")
    return problems


def find_cycles(tasks: list[Task]) -> list[str]:
    index = by_id(tasks)
    state: dict[str, int] = {}
    cycles: list[str] = []

    def visit(tid: str, path: list[str]) -> None:
        state[tid] = 1
        for dep in index[tid].depends:
            if dep not in index:
                continue
            if state.get(dep) == 1:
                cycles.append(" -> ".join(path + [tid, dep]))
            elif state.get(dep) is None:
                visit(dep, path + [tid])
        state[tid] = 2

    for t in tasks:
        if state.get(t.id) is None:
            visit(t.id, [])
    return cycles


def validate(tasks: list[Task]) -> list[str]:
    errors: list[str] = []
    index = by_id(tasks)
    if not tasks:
        errors.append(f"no task files in {BACKLOG}")
    for t in tasks:
        if not t.title or t.id != t.path.stem:
            errors.append(f"{t.path.name}: first line must be '# {t.path.stem}: <title>'")
        owner = t.fields.get("Owner")
        if owner and owner[1] not in TEAMS:
            errors.append(f"{t.id}: invalid owner '{owner[1]}'")
        for f in FIELDS:
            if f not in t.fields:
                errors.append(f"{t.id}: missing field '{f}'")
        if t.status != "done":
            errors.append(f"{t.id}: status '{t.status}'; open tasks live in Notion, docs/backlog/ holds only finished ones")
        if not t.acs:
            errors.append(f"{t.id}: no acceptance criteria")
        for dep in t.depends:
            if dep not in index:
                errors.append(f"{t.id}: unknown dependency {dep}")
        if t.status == "done":
            errors.extend(report_problems(t.id, [ac_id for _, ac_id, _, _ in t.acs]))
            for _, ac_id, checked, _ in t.acs:
                if not checked:
                    errors.append(f"{t.id}: done but {ac_id} not ticked")
            for dep in t.depends:
                if dep in index and index[dep].status != "done":
                    errors.append(f"{t.id}: done but dependency {dep} is not done")
    errors.extend(f"dependency cycle: {c}" for c in find_cycles(tasks))
    return errors


def cmd_show(tasks: list[Task], tid: str) -> int:
    t = by_id(tasks).get(tid)
    if not t:
        print(f"unknown task {tid}", file=sys.stderr)
        return 1
    print("\n".join(t.lines).rstrip())
    return 0


def cmd_check_done(tid: str, count: str) -> int:
    if not re.fullmatch(r"T-\d{3}", tid) or not re.fullmatch(r"[1-9]\d?", count):
        print("usage: backlog.py check-done T-NNN <number of acceptance criteria>", file=sys.stderr)
        return 1
    problems = report_problems(tid, [f"AC{n}" for n in range(1, int(count) + 1)])
    if problems:
        print("REFUSED: the task is not done:\n  " + "\n  ".join(problems), file=sys.stderr)
        return 1
    print(f"{tid}: the report allows done")
    return 0


def main(argv: list[str]) -> int:
    if not argv:
        print(__doc__)
        return 1
    cmd, args = argv[0], argv[1:]
    if cmd == "check-done" and len(args) == 2:
        return cmd_check_done(args[0], args[1])
    tasks = load()
    if cmd == "show" and len(args) == 1:
        return cmd_show(tasks, args[0])
    if cmd == "validate":
        errors = validate(tasks)
        for e in errors:
            print(e, file=sys.stderr)
        if not errors:
            print(f"OK: {len(tasks)} archived tasks")
        return 1 if errors else 0
    print(__doc__)
    return 1


def run(argv: list[str]) -> int:
    """`main` with its output written in one piece at the end. A reader that has seen enough (`| grep -q`, `| head`)
    closes the pipe early; that is not a failure of the command, which would otherwise fail a `pipefail` pipeline."""
    output = io.StringIO()
    try:
        with contextlib.redirect_stdout(output):
            code = main(argv)
    finally:
        try:
            if sys.stdout is not None:  # None: started with a closed stdout (`>&-`)
                sys.stdout.write(output.getvalue())
                sys.stdout.flush()
        except BrokenPipeError:
            # The interpreter flushes stdout once more at exit.
            os.dup2(os.open(os.devnull, os.O_WRONLY), sys.stdout.fileno())
    return code


if __name__ == "__main__":
    sys.exit(run(sys.argv[1:]))
