#!/usr/bin/env python3
"""Backlog tool for docs/BACKLOG.md.

Usage:
  backlog.py status                 counts per status + in-progress/blocked tasks
  backlog.py ready                  todo tasks whose dependencies are all done
  backlog.py show T-001             print one task
  backlog.py set T-001 <status>     change status (done requires a PASS report)
  backlog.py attempt T-001          record a failed attempt; 3rd failure -> blocked
  backlog.py check-done T-001       exit 0 if the task's report allows `done`
  backlog.py validate               format, dependencies, cycles, done-without-report

Exit codes: 0 ok, 1 validation/usage error.
"""
from __future__ import annotations

import os
import re
import sys
from dataclasses import dataclass, field
from pathlib import Path

ROOT = Path(os.environ.get("VIBE_REPO_ROOT", Path(__file__).resolve().parent.parent))
BACKLOG = ROOT / "docs" / "BACKLOG.md"
REPORTS = ROOT / "docs" / "reports"

STATUSES = ("todo", "in_progress", "done", "blocked", "needs_decision")
MAX_ATTEMPTS = 3
FIELDS = ("Status", "Depends", "Attempts", "Milestone", "Description", "Acceptance")

HEADING_RE = re.compile(r"^### (T-\d{3}): (.+)$")
FIELD_RE = re.compile(r"^- (\w+):\s*(.*)$")
AC_RE = re.compile(r"^  - \[( |x)\] (AC\d+): (.+)$")
ATTEMPTS_RE = re.compile(r"^(\d+)/(\d+)$")


@dataclass
class Task:
    id: str
    title: str
    start: int  # line index of heading
    end: int  # line index after last line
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

    @property
    def attempts(self) -> int:
        m = ATTEMPTS_RE.match(self.fields.get("Attempts", (-1, "0/3"))[1].strip())
        return int(m.group(1)) if m else 0


def load() -> tuple[list[str], list[Task]]:
    lines = BACKLOG.read_text(encoding="utf-8").splitlines()
    tasks: list[Task] = []
    current: Task | None = None
    for i, line in enumerate(lines):
        m = HEADING_RE.match(line)
        if m:
            if current:
                current.end = i
            current = Task(m.group(1), m.group(2).strip(), i, len(lines))
            tasks.append(current)
            continue
        if current is None:
            continue
        if line.startswith("## ") or line.startswith("### "):
            current.end = i
            current = None
            continue
        fm = FIELD_RE.match(line)
        if fm and fm.group(1) in FIELDS:
            current.fields[fm.group(1)] = (i, fm.group(2))
            continue
        am = AC_RE.match(line)
        if am:
            current.acs.append((i, am.group(2), am.group(1) == "x", am.group(3)))
    return lines, tasks


def save(lines: list[str]) -> None:
    BACKLOG.write_text("\n".join(lines) + "\n", encoding="utf-8")


def by_id(tasks: list[Task]) -> dict[str, Task]:
    return {t.id: t for t in tasks}


def report_problems(task: Task) -> list[str]:
    """Reasons why `task` may not be marked done (empty list = OK)."""
    path = REPORTS / f"{task.id}.md"
    if not path.exists():
        return [f"{task.id}: missing report {path.relative_to(ROOT)}"]
    text = path.read_text(encoding="utf-8")
    problems = []
    if not re.search(r"^Verdict:\s*PASS\s*$", text, re.M):
        problems.append(f"{task.id}: report has no 'Verdict: PASS' line")
    if not re.search(r"^Review:\s*APPROVE\s*$", text, re.M):
        problems.append(f"{task.id}: report has no 'Review: APPROVE' line")
    for _, ac_id, _, _ in task.acs:
        if not re.search(rf"^\|\s*{ac_id}\s*\|\s*PASS\b[^|]*\|", text, re.M):
            problems.append(f"{task.id}: {ac_id} is not PASS in the report")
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
    seen: set[str] = set()
    index = by_id(tasks)
    for t in tasks:
        if t.id in seen:
            errors.append(f"{t.id}: duplicate id")
        seen.add(t.id)
        for f in FIELDS:
            if f not in t.fields:
                errors.append(f"{t.id}: missing field '{f}'")
        if t.status not in STATUSES:
            errors.append(f"{t.id}: invalid status '{t.status}'")
        if not ATTEMPTS_RE.match(t.fields.get("Attempts", (-1, ""))[1].strip()):
            errors.append(f"{t.id}: Attempts must look like 'n/{MAX_ATTEMPTS}'")
        if not t.acs:
            errors.append(f"{t.id}: no acceptance criteria")
        for dep in t.depends:
            if dep not in index:
                errors.append(f"{t.id}: unknown dependency {dep}")
        if t.status == "done":
            errors.extend(report_problems(t))
            for _, ac_id, checked, _ in t.acs:
                if not checked:
                    errors.append(f"{t.id}: done but {ac_id} not ticked")
            for dep in t.depends:
                if dep in index and index[dep].status != "done":
                    errors.append(f"{t.id}: done but dependency {dep} is not done")
    errors.extend(f"dependency cycle: {c}" for c in find_cycles(tasks))
    return errors


def ready(tasks: list[Task]) -> list[Task]:
    index = by_id(tasks)
    return [
        t
        for t in tasks
        if t.status == "todo" and all(d in index and index[d].status == "done" for d in t.depends)
    ]


def cmd_status(tasks: list[Task]) -> int:
    counts = {s: 0 for s in STATUSES}
    for t in tasks:
        counts[t.status] = counts.get(t.status, 0) + 1
    print(" ".join(f"{s}={n}" for s, n in counts.items()))
    for s in ("in_progress", "blocked", "needs_decision"):
        for t in tasks:
            if t.status == s:
                print(f"{s}: {t.id} {t.title} (attempts {t.attempts}/{MAX_ATTEMPTS})")
    return 0


def cmd_ready(tasks: list[Task]) -> int:
    r = ready(tasks)
    if not r:
        print("NO_READY_TASKS")
    for t in r:
        print(f"{t.id} [{t.fields.get('Milestone', (0, '?'))[1]}] {t.title}")
    return 0


def cmd_show(lines: list[str], tasks: list[Task], tid: str) -> int:
    t = by_id(tasks).get(tid)
    if not t:
        print(f"unknown task {tid}", file=sys.stderr)
        return 1
    print("\n".join(lines[t.start : t.end]).rstrip())
    return 0


def set_field(lines: list[str], t: Task, name: str, value: str) -> None:
    idx, _ = t.fields[name]
    lines[idx] = f"- {name}: {value}"


def cmd_set(lines: list[str], tasks: list[Task], tid: str, status: str) -> int:
    t = by_id(tasks).get(tid)
    if not t:
        print(f"unknown task {tid}", file=sys.stderr)
        return 1
    if status not in STATUSES:
        print(f"invalid status {status}; use one of {', '.join(STATUSES)}", file=sys.stderr)
        return 1
    if status == "done":
        problems = report_problems(t)
        index = by_id(tasks)
        problems += [f"{tid}: dependency {d} is not done" for d in t.depends if index[d].status != "done"]
        if problems:
            print("REFUSED: task cannot be marked done:\n  " + "\n  ".join(problems), file=sys.stderr)
            return 1
        for idx, ac_id, _, text in t.acs:
            lines[idx] = f"  - [x] {ac_id}: {text}"
    set_field(lines, t, "Status", status)
    save(lines)
    print(f"{tid} -> {status}")
    return 0


def cmd_attempt(lines: list[str], tasks: list[Task], tid: str) -> int:
    t = by_id(tasks).get(tid)
    if not t:
        print(f"unknown task {tid}", file=sys.stderr)
        return 1
    n = t.attempts + 1
    set_field(lines, t, "Attempts", f"{n}/{MAX_ATTEMPTS}")
    if n >= MAX_ATTEMPTS:
        set_field(lines, t, "Status", "blocked")
        save(lines)
        print(f"{tid}: attempt {n}/{MAX_ATTEMPTS} failed -> blocked. Document the reason in docs/PROGRESS.md.")
    else:
        save(lines)
        print(f"{tid}: attempt {n}/{MAX_ATTEMPTS} failed; retry allowed.")
    return 0


def main(argv: list[str]) -> int:
    if not argv:
        print(__doc__)
        return 1
    lines, tasks = load()
    cmd, args = argv[0], argv[1:]
    if cmd == "status":
        return cmd_status(tasks)
    if cmd == "ready":
        return cmd_ready(tasks)
    if cmd == "show" and len(args) == 1:
        return cmd_show(lines, tasks, args[0])
    if cmd == "set" and len(args) == 2:
        return cmd_set(lines, tasks, args[0], args[1])
    if cmd == "attempt" and len(args) == 1:
        return cmd_attempt(lines, tasks, args[0])
    if cmd == "check-done" and len(args) == 1:
        t = by_id(tasks).get(args[0])
        problems = report_problems(t) if t else [f"unknown task {args[0]}"]
        for p in problems:
            print(p, file=sys.stderr)
        return 1 if problems else 0
    if cmd == "validate":
        errors = validate(tasks)
        for e in errors:
            print(e, file=sys.stderr)
        if not errors:
            print(f"OK: {len(tasks)} tasks")
        return 1 if errors else 0
    print(__doc__)
    return 1


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
