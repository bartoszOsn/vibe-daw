#!/usr/bin/env python3
"""Backlog tool for docs/backlog/T-NNN.md (one file per task; format rules in docs/BACKLOG.md).

Usage:
  backlog.py status                 counts per status + in-progress/blocked tasks
  backlog.py ready                  todo tasks whose dependencies are all done
  backlog.py show T-001             print one task
  backlog.py claim T-001 team-a     take a ready task for a team (in_progress + Owner); refuses a taken one
  backlog.py set T-001 <status>     change status (done requires a PASS report)
  backlog.py attempt T-001          record a failed attempt; 3rd failure -> blocked
  backlog.py check-done T-001       exit 0 if the task's report allows `done`
  backlog.py validate               format, dependencies, cycles, done-without-report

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

STATUSES = ("todo", "in_progress", "done", "blocked", "needs_decision")
MAX_ATTEMPTS = 3
FIELDS = ("Status", "Depends", "Attempts", "Milestone", "Description", "Acceptance")

TEAMS = ("team-a", "team-b")

HEADING_RE = re.compile(r"^# (T-\d{3}): (.+)$")
FIELD_RE = re.compile(r"^- (\w+):\s*(.*)$")
AC_RE = re.compile(r"^  - \[( |x)\] (AC\d+): (.+)$")
ATTEMPTS_RE = re.compile(r"^(\d+)/(\d+)$")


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

    @property
    def attempts(self) -> int:
        m = ATTEMPTS_RE.match(self.fields.get("Attempts", (-1, "0/3"))[1].strip())
        return int(m.group(1)) if m else 0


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


def save(task: Task) -> None:
    task.path.write_text("\n".join(task.lines) + "\n", encoding="utf-8")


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
                owner = f", {t.fields['Owner'][1]}" if "Owner" in t.fields else ""
                print(f"{s}: {t.id} {t.title} (attempts {t.attempts}/{MAX_ATTEMPTS}{owner})")
    return 0


def cmd_ready(tasks: list[Task]) -> int:
    r = ready(tasks)
    if not r:
        print("NO_READY_TASKS")
    for t in r:
        print(f"{t.id} [{t.fields.get('Milestone', (0, '?'))[1]}] {t.title}")
    return 0


def cmd_show(tasks: list[Task], tid: str) -> int:
    t = by_id(tasks).get(tid)
    if not t:
        print(f"unknown task {tid}", file=sys.stderr)
        return 1
    print("\n".join(t.lines).rstrip())
    return 0


def set_field(t: Task, name: str, value: str) -> None:
    idx, _ = t.fields[name]
    t.lines[idx] = f"- {name}: {value}"
    t.fields[name] = (idx, value)


def cmd_claim(tasks: list[Task], tid: str, team: str) -> int:
    t = by_id(tasks).get(tid)
    if team not in TEAMS:
        print(f"unknown team {team}; use one of {', '.join(TEAMS)}", file=sys.stderr)
        return 1
    if t is None or t not in ready(tasks):
        print(f"REFUSED: {tid} is not ready (status {t.status if t else 'unknown'})", file=sys.stderr)
        return 1
    set_field(t, "Status", "in_progress")
    if "Owner" in t.fields:
        set_field(t, "Owner", team)
    else:
        t.lines.insert(t.fields["Status"][0] + 1, f"- Owner: {team}")
    save(t)
    print(f"{tid} -> in_progress ({team}). The claim counts only once it is pushed (scripts/worktree.sh claim does both).")
    return 0


def cmd_set(tasks: list[Task], tid: str, status: str) -> int:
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
            t.lines[idx] = f"  - [x] {ac_id}: {text}"
    set_field(t, "Status", status)
    save(t)
    print(f"{tid} -> {status}")
    return 0


def cmd_attempt(tasks: list[Task], tid: str) -> int:
    t = by_id(tasks).get(tid)
    if not t:
        print(f"unknown task {tid}", file=sys.stderr)
        return 1
    n = t.attempts + 1
    set_field(t, "Attempts", f"{n}/{MAX_ATTEMPTS}")
    if n >= MAX_ATTEMPTS:
        set_field(t, "Status", "blocked")
        save(t)
        print(f"{tid}: attempt {n}/{MAX_ATTEMPTS} failed -> blocked. Document the reason in docs/PROGRESS.md.")
    else:
        save(t)
        print(f"{tid}: attempt {n}/{MAX_ATTEMPTS} failed; retry allowed.")
    return 0


def main(argv: list[str]) -> int:
    if not argv:
        print(__doc__)
        return 1
    tasks = load()
    cmd, args = argv[0], argv[1:]
    if cmd == "status":
        return cmd_status(tasks)
    if cmd == "ready":
        return cmd_ready(tasks)
    if cmd == "show" and len(args) == 1:
        return cmd_show(tasks, args[0])
    if cmd == "claim" and len(args) == 2:
        return cmd_claim(tasks, args[0], args[1])
    if cmd == "set" and len(args) == 2:
        return cmd_set(tasks, args[0], args[1])
    if cmd == "attempt" and len(args) == 1:
        return cmd_attempt(tasks, args[0])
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
