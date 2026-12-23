#!/usr/bin/env python3
"""T-043 AC1: scripts/ci/fetch_release_asset.py (offline mode) unpacks an asset only when its SHA-256 equals the
pin; an empty or wrong pin, a missing/ambiguous asset, a wrong tag and a zip member escaping the folder are refused
before anything is unpacked.

Usage: test_fetch_release_asset.py [unittest args]
"""

from __future__ import annotations

import contextlib
import hashlib
import importlib.util
import io
import json
import shutil
import subprocess
import sys
import tempfile
import unittest
import urllib.error
import zipfile
from pathlib import Path
from unittest import mock

SCRIPT = Path(__file__).resolve().parents[2] / "scripts" / "ci" / "fetch_release_asset.py"
TAG = "9.9.9"


def load_script():  # type: ignore[no-untyped-def]
    spec = importlib.util.spec_from_file_location("fetch_release_asset", SCRIPT)
    assert spec and spec.loader
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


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
        self.assert_refused(self.run_fetch(self.sha, tag="0.0.1"), "release tag is")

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


class MissingTagTests(unittest.TestCase):
    """The HTTP layer (urllib.request.urlopen) is mocked: no network access."""

    def setUp(self) -> None:
        self.module = load_script()
        tmp = tempfile.TemporaryDirectory(prefix="vibe-fetch-404-")
        self.addCleanup(tmp.cleanup)
        self.dest = Path(tmp.name).resolve() / "out"
        self.urls: list[str] = []

    def fake_urlopen(self, releases: object, list_status: int = 200):  # type: ignore[no-untyped-def]
        def urlopen(request, timeout=None):  # type: ignore[no-untyped-def]
            url = request.full_url
            self.urls.append(url)
            if "/releases/tags/" in url:
                raise urllib.error.HTTPError(url, 404, "Not Found", None, io.BytesIO(b"{}"))  # type: ignore[arg-type]
            if url.endswith("/releases?per_page=20"):
                if list_status != 200:
                    raise urllib.error.HTTPError(url, list_status, "Error", None, io.BytesIO(b"{}"))  # type: ignore[arg-type]
                return io.BytesIO(json.dumps(releases).encode())
            raise AssertionError(f"unexpected URL {url}")
        return urlopen

    def run_main(self, urlopen) -> tuple[int, str]:  # type: ignore[no-untyped-def]
        argv = ["fetch_release_asset.py", "--repo", "owner/releases", "--tag", "release_xt_1.3.4",
                "--asset-regex", r"\.zip$", "--sha256", "", "--dest", str(self.dest)]
        out = io.StringIO()
        with mock.patch.object(self.module.urllib.request, "urlopen", urlopen), \
                mock.patch.object(self.module.time, "sleep", lambda _s: None), \
                mock.patch.object(sys, "argv", argv), contextlib.redirect_stdout(out), \
                contextlib.redirect_stderr(io.StringIO()):
            code = self.module.main()
        return code, out.getvalue()

    def test_ac1_missing_tag_lists_available_tags_and_fails(self) -> None:
        code, out = self.run_main(self.fake_urlopen([{"tag_name": "1.3.4"}, {"tag_name": "1.3.3"}, {"tag_name": "Nightly"}]))
        self.assertEqual(code, 1, out)
        tags = [line for line in out.splitlines() if line.startswith("AVAILABLE_TAG ")]
        self.assertEqual(tags, ["AVAILABLE_TAG 1.3.4", "AVAILABLE_TAG 1.3.3", "AVAILABLE_TAG Nightly"])
        self.assertIn("FAIL: GET https://api.github.com/repos/owner/releases/releases/tags/release_xt_1.3.4 failed: "
                      "HTTP Error 404", out)
        self.assertLess(out.index("AVAILABLE_TAG"), out.index("FAIL:"))
        # The 404 is not retried; one tag lookup, one listing, nothing downloaded or unpacked.
        self.assertEqual(self.urls, ["https://api.github.com/repos/owner/releases/releases/tags/release_xt_1.3.4",
                                     "https://api.github.com/repos/owner/releases/releases?per_page=20"])
        self.assertFalse(self.dest.exists())
        self.assertNotIn("UNPACKED=", out)

    def test_ac1_missing_tag_with_no_releases_still_fails_clearly(self) -> None:
        code, out = self.run_main(self.fake_urlopen([]))
        self.assertEqual(code, 1, out)
        self.assertIn("has no releases", out)
        self.assertFalse([line for line in out.splitlines() if line.startswith("AVAILABLE_TAG ")], out)
        self.assertFalse(self.dest.exists())

    def test_ac1_missing_tag_when_listing_also_fails(self) -> None:
        code, out = self.run_main(self.fake_urlopen(None, list_status=404))
        self.assertEqual(code, 1, out)
        self.assertIn("could not list the releases of owner/releases", out)
        self.assertIn("FAIL: ", out)
        self.assertFalse(self.dest.exists())

if __name__ == "__main__":
    unittest.main(verbosity=2)
