#!/usr/bin/env python3
"""T-043 AC1: scripts/ci/fetch_release_asset.py (offline mode) unpacks an asset only when its SHA-256 equals the
pin; an empty or wrong pin, a missing/ambiguous asset, a wrong tag and a zip member escaping the folder are refused
before anything is unpacked.

Usage: test_fetch_release_asset.py [unittest args]
"""

from __future__ import annotations

import hashlib
import json
import shutil
import subprocess
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path

SCRIPT = Path(__file__).resolve().parents[2] / "scripts" / "ci" / "fetch_release_asset.py"
TAG = "release_xt_9.9.9"


class FetchReleaseAssetTests(unittest.TestCase):
    def setUp(self) -> None:
        tmp = tempfile.TemporaryDirectory(prefix="vibe-fetch-")
        self.addCleanup(tmp.cleanup)
        # Resolved: on Windows runners %TEMP% can be an 8.3 short path (RUNNER~1) while the script prints resolved
        # paths, so every path comparison below uses resolved paths.
        self.tmp = Path(tmp.name).resolve()
        self.archive = self.tmp / "plugin-win64-pluginsonly.zip"
        with zipfile.ZipFile(self.archive, "w") as z:
            z.writestr("Surge XT.vst3/Contents/x86_64-win/Surge XT.vst3", b"not a real plugin")
        self.sha = hashlib.sha256(self.archive.read_bytes()).hexdigest()
        self.dest = (self.tmp / "out").resolve()

    def run_fetch(self, sha: str, regex: str = r"win64.*pluginsonly\.zip$", tag: str = TAG,
                  assets: list[str] | None = None, archive: Path | None = None,
                  digest: str | None = "pinned") -> subprocess.CompletedProcess[str]:
        names = assets if assets is not None else [self.archive.name, "plugin-linux-x64.deb", "plugin-macOS.dmg"]
        metadata = self.tmp / "release.json"
        metadata.write_text(json.dumps({
            "tag_name": TAG,
            "assets": [{"name": n, "size": 1, "browser_download_url": f"https://example.invalid/{n}",
                        "digest": f"sha256:{self.sha}" if digest == "pinned" else digest} for n in names],
        }))
        return subprocess.run(
            [sys.executable, str(SCRIPT), "--repo", "owner/repo", "--tag", tag, "--asset-regex", regex,
             "--sha256", sha, "--dest", str(self.dest), "--metadata-file", str(metadata),
             "--asset-file", str(archive or self.archive)],
            capture_output=True, text=True, timeout=60)

    def assert_refused(self, completed: subprocess.CompletedProcess[str], message: str) -> None:
        self.assertEqual(completed.returncode, 1, completed.stdout + completed.stderr)
        self.assertIn(message, completed.stdout)
        self.assertFalse((self.dest / "unpacked").exists(), "nothing may be unpacked")

    def test_ac1_matching_pin_unpacks(self) -> None:
        completed = self.run_fetch(self.sha)
        self.assertEqual(completed.returncode, 0, completed.stdout + completed.stderr)
        unpacked = [line.removeprefix("UNPACKED=") for line in completed.stdout.splitlines()
                    if line.startswith("UNPACKED=")]
        self.assertEqual(len(unpacked), 1, completed.stdout)
        self.assertEqual(Path(unpacked[0]).resolve(), (self.dest / "unpacked").resolve())
        self.assertTrue((self.dest / "unpacked" / "Surge XT.vst3" / "Contents" / "x86_64-win" / "Surge XT.vst3").is_file())

    def test_ac1_uppercase_pin_is_accepted(self) -> None:
        self.assertEqual(self.run_fetch(self.sha.upper()).returncode, 0)

    def test_ac1_empty_pin_is_refused_and_hash_is_printed(self) -> None:
        completed = self.run_fetch("")
        self.assert_refused(completed, "no valid pinned SHA-256")
        self.assertIn(self.sha, completed.stdout)

    def test_ac1_wrong_pin_is_refused(self) -> None:
        completed = self.run_fetch("0" * 64)
        self.assert_refused(completed, "SHA-256 mismatch")
        self.assertIn(f"ASSET {self.archive.name} DIGEST sha256:{self.sha} COMPUTED_SHA256 {self.sha}\n",
                      completed.stdout)

    def test_ac1_empty_pin_prints_greppable_lines_for_every_asset(self) -> None:
        completed = self.run_fetch("")
        self.assert_refused(completed, "no valid pinned SHA-256")
        lines = [line for line in completed.stdout.splitlines() if line.startswith("ASSET ")]
        self.assertEqual(lines, [
            f"ASSET {self.archive.name} DIGEST sha256:{self.sha}",
            f"ASSET plugin-linux-x64.deb DIGEST sha256:{self.sha}",
            f"ASSET plugin-macOS.dmg DIGEST sha256:{self.sha}",
            f"ASSET {self.archive.name} DIGEST sha256:{self.sha} COMPUTED_SHA256 {self.sha}",
        ])

    def test_ac1_null_release_digest_still_prints_computed_hash(self) -> None:
        completed = self.run_fetch("", digest=None)
        self.assert_refused(completed, "no valid pinned SHA-256")
        self.assertIn(f"ASSET {self.archive.name} DIGEST null COMPUTED_SHA256 {self.sha}\n", completed.stdout)
        shutil.rmtree(self.dest)  # the script refuses an existing destination
        valid = self.run_fetch(self.sha, digest=None)
        self.assertEqual(valid.returncode, 0, "a null digest does not block a valid pin:\n" + valid.stdout)

    def test_ac1_asset_list_is_printed_when_selection_fails(self) -> None:
        completed = self.run_fetch(self.sha, regex=r"\.nothing$")
        self.assert_refused(completed, "expected exactly one asset")
        self.assertIn(f"ASSET plugin-macOS.dmg DIGEST sha256:{self.sha}\n", completed.stdout)

    def test_ac1_asset_selection_must_be_unique(self) -> None:
        self.assert_refused(self.run_fetch(self.sha, regex=r"\.nothing$"), "expected exactly one asset")
        self.assert_refused(self.run_fetch(self.sha, regex=r"plugin"), "expected exactly one asset")

    def test_ac1_wrong_release_tag_is_refused(self) -> None:
        self.assert_refused(self.run_fetch(self.sha, tag="release_xt_0.0.1"), "release tag is")

    def test_zip_member_escaping_the_folder_is_refused(self) -> None:
        evil = self.tmp / "evil" / self.archive.name
        evil.parent.mkdir()
        with zipfile.ZipFile(evil, "w") as z:
            z.writestr("../escaped.txt", b"x")
        self.sha = hashlib.sha256(evil.read_bytes()).hexdigest()
        completed = self.run_fetch(self.sha, archive=evil)
        self.assertEqual(completed.returncode, 1, completed.stdout)
        self.assertIn("escapes the destination", completed.stdout)
        self.assertFalse((self.dest / "escaped.txt").exists())


if __name__ == "__main__":
    unittest.main(verbosity=2)
