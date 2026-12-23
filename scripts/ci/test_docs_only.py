"""Unit tests of docs_only.py (run by CI: python3 -m unittest discover -s scripts/ci)."""
import unittest

from docs_only import changed_files, needs_build


class DocsOnly(unittest.TestCase):
    def test_documentation_needs_no_build(self):
        self.assertFalse(needs_build(["docs/PRD.md", "docs/reports/T-075/a.png", "CLAUDE.md", ".claude/agents/tester.md"]))

    def test_any_code_or_ci_file_needs_a_build(self):
        for path in ("engine/src/EngineHost.cpp", ".github/workflows/ci.yml", "tests/goldens/README.md", "scripts/setup.sh"):
            self.assertTrue(needs_build(["docs/PRD.md", path]), path)

    def test_unknown_changes_need_a_build(self):
        self.assertTrue(needs_build([]))
        self.assertTrue(needs_build(changed_files("0" * 40, "HEAD")))


if __name__ == "__main__":
    unittest.main()
