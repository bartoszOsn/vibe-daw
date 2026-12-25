"""T-191 AC2: `backlog.py ... | grep -q x` under `pipefail` must not fail because grep stops reading early."""
import os
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

SCRIPT = Path(__file__).resolve().parents[1] / "backlog.py"
TASK = """# T-001: One
- Status: todo
- Depends: none
- Attempts: 0/3
- Milestone: P2
- Description: text
- Acceptance:
  - [ ] AC1: text
"""


class ClosedReader(unittest.TestCase):
    def setUp(self):
        self.root = Path(tempfile.mkdtemp(prefix="vibe-backlog-"))
        self.addCleanup(shutil.rmtree, self.root)
        self.task = self.root / "docs" / "backlog" / "T-001.md"
        self.task.parent.mkdir(parents=True)
        self.task.write_text(TASK, encoding="utf-8")

    def run_with_closed_reader(self, *args, unbuffered):
        """Runs backlog.py with a stdout whose reader is already gone: the worst case of the race, every time."""
        env = {k: v for k, v in os.environ.items() if k != "PYTHONUNBUFFERED"}
        env["VIBE_REPO_ROOT"] = str(self.root)
        if unbuffered:
            env["PYTHONUNBUFFERED"] = "1"
        read_end, write_end = os.pipe()
        os.close(read_end)
        try:
            return subprocess.run(
                [sys.executable, str(SCRIPT), *args], stdout=write_end, stderr=subprocess.PIPE, text=True, env=env,
                timeout=60,
            )
        finally:
            os.close(write_end)

    def test_t191_ac2_success_stays_success(self):
        for unbuffered in (False, True):
            for args in (["ready"], ["status"], ["validate"], ["show", "T-001"]):
                with self.subTest(args=args, unbuffered=unbuffered):
                    result = self.run_with_closed_reader(*args, unbuffered=unbuffered)
                    self.assertEqual((result.returncode, result.stderr), (0, ""))

    def test_t191_ac2_failure_stays_failure(self):
        for unbuffered in (False, True):
            result = self.run_with_closed_reader("show", "T-009", unbuffered=unbuffered)
            self.assertEqual((result.returncode, result.stderr), (1, "unknown task T-009\n"))
            result = self.run_with_closed_reader("set", "T-001", "done", unbuffered=unbuffered)
            self.assertEqual(result.returncode, 1)
            self.assertIn("REFUSED", result.stderr)

    def test_t191_ac2_changes_are_saved(self):
        result = self.run_with_closed_reader("claim", "T-001", "team-a", unbuffered=True)
        self.assertEqual((result.returncode, result.stderr), (0, ""))
        self.assertTrue(re.search(r"^- Owner: team-a$", self.task.read_text(encoding="utf-8"), re.M))

    @unittest.skipIf(os.name == "nt", "needs a POSIX shell")
    def test_t210_closed_stdout_keeps_the_exit_code(self):
        """`backlog.py ... >&-`: Python then has no sys.stdout at all."""
        env = {**os.environ, "VIBE_REPO_ROOT": str(self.root)}
        for args, code, message in (
            (["validate"], 0, ""),
            (["show", "T-001"], 0, ""),
            (["show", "T-009"], 1, "unknown task T-009\n"),
        ):
            with self.subTest(args=args):
                result = subprocess.run(
                    ["sh", "-c", 'exec "$@" >&-', "sh", sys.executable, str(SCRIPT), *args],
                    stderr=subprocess.PIPE, text=True, env=env, timeout=60,
                )
                self.assertEqual((result.returncode, result.stderr), (code, message))

    @unittest.skipUnless(os.path.exists("/dev/full"), "needs /dev/full (Linux)")
    def test_t191_ac2_other_write_errors_stay_visible(self):
        with open("/dev/full", "w", encoding="utf-8") as full:
            result = subprocess.run(
                [sys.executable, str(SCRIPT), "show", "T-001"], stdout=full, stderr=subprocess.PIPE, text=True,
                env={**os.environ, "VIBE_REPO_ROOT": str(self.root)}, timeout=60,
            )
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("No space left", result.stderr)


if __name__ == "__main__":
    unittest.main()
