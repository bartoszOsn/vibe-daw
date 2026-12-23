#!/usr/bin/env python3
"""T-051 AC3: the playback benchmark runs only in its own workflow, triggered by `schedule` and `workflow_dispatch`.

Checks (text-based, Python standard library only; the workflow files are plain YAML written by us):
- .github/workflows/benchmark.yml has exactly the triggers `schedule` and `workflow_dispatch` (no push/pull_request),
  builds with the linux-release preset and -DVIBE_BUILD_BENCHMARKS=ON and runs only the `benchmark` CTest label;
- no other workflow turns the benchmark on, so it never runs on push/PR and cannot block a merge;
- VIBE_BUILD_BENCHMARKS defaults to OFF, so the normal build and test suite do not include it.

Usage: check_benchmark_workflow.py <repository root>
"""

import re
import sys
from pathlib import Path


def triggers(workflow_text: str) -> list[str]:
    """Keys of the top-level `on:` mapping."""
    lines = workflow_text.splitlines()
    keys: list[str] = []
    inside = False
    for line in lines:
        if re.match(r"^on:\s*(#.*)?$", line):
            inside = True
            continue
        if inside:
            if line.strip() == "" or line.lstrip().startswith("#"):
                continue
            if not line.startswith(" "):
                break
            match = re.match(r"^  ([A-Za-z_]+):", line)
            if match:
                keys.append(match.group(1))
    return keys


def main() -> int:
    root = Path(sys.argv[1])
    workflows = root / ".github" / "workflows"
    failures: list[str] = []

    benchmark = (workflows / "benchmark.yml").read_text(encoding="utf-8")
    found = triggers(benchmark)
    print(f"benchmark.yml triggers: {found}")
    if sorted(found) != ["schedule", "workflow_dispatch"]:
        failures.append(f"benchmark.yml must be triggered only by schedule and workflow_dispatch, found {found}")
    if "PRESET: linux-release" not in benchmark:
        failures.append("benchmark.yml must build with the linux-release preset")
    if "-DVIBE_BUILD_BENCHMARKS=ON" not in benchmark:
        failures.append("benchmark.yml must configure with -DVIBE_BUILD_BENCHMARKS=ON")
    if "-L benchmark" not in benchmark:
        failures.append("benchmark.yml must run only the CTest label 'benchmark'")

    for other in sorted(workflows.glob("*.y*ml")):
        if other.name == "benchmark.yml":
            continue
        text = other.read_text(encoding="utf-8")
        if "VIBE_BUILD_BENCHMARKS" in text or "vibe-benchmarks" in text or "-L benchmark" in text:
            failures.append(f"{other.name} must not build or run the benchmark")

    cmake = (root / "CMakeLists.txt").read_text(encoding="utf-8")
    if not re.search(r'option\(VIBE_BUILD_BENCHMARKS\s+"[^"]*"\s+OFF\)', cmake):
        failures.append("VIBE_BUILD_BENCHMARKS must default to OFF")

    for failure in failures:
        print(f"FAIL: {failure}")
    if not failures:
        print("OK: benchmark workflow runs only on schedule and workflow_dispatch; off in the normal build")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
