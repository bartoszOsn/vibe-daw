#!/usr/bin/env python3
"""T-148 integration tests: sample folders (samples.*) over JSON-RPC against a real `vibe-engine --headless`.

AC1: while a tree of 5,000 files is indexed, no request waits longer than 50 ms; a search answers in under 100 ms.
AC2: added and removed files appear after a rescan; the folders survive a restart with the same --settings-dir.
AC3: Unicode names and a missing folder work. (An unreadable folder: tests/unit/SampleLibraryTests.cpp.)
Also: a read-only connection may query and rescan, but not change the folders; the engine quits by itself after the
last folder was removed.

Usage: test_samples.py <vibe-engine> [unittest args]
"""

from __future__ import annotations

import io
import os
import sys
import tempfile
import time
import unittest
import wave
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import test_rpc_server  # noqa: E402
from test_rpc_server import Engine  # noqa: E402

PERMISSION_DENIED = -32012


def tiny_wav() -> bytes:
    data = io.BytesIO()
    with wave.open(data, "wb") as out:
        out.setnchannels(1)
        out.setsampwidth(2)
        out.setframerate(48000)
        out.writeframes(b"\x00\x10" * 480)
    return data.getvalue()


class SampleFolderTests(unittest.TestCase):
    def setUp(self) -> None:
        self.tmp = tempfile.TemporaryDirectory(prefix="vibe-samples-")
        self.addCleanup(self.tmp.cleanup)
        self.settings = os.path.join(self.tmp.name, "settings")
        self.samples = Path(self.tmp.name) / "Próbki"
        self.samples.mkdir()

    def start_engine(self, *extra_args: str) -> Engine:
        engine = Engine(["--settings-dir", self.settings, *extra_args])
        self.addCleanup(engine.stop)
        return engine

    def result(self, client, method: str, params: dict | None = None) -> dict:  # type: ignore[no-untyped-def]
        response = client.call(method, params)
        self.assertIn("result", response, response)
        return response["result"]

    def wait_for_scan(self, client) -> list[dict]:  # type: ignore[no-untyped-def]
        deadline = time.monotonic() + 60
        while time.monotonic() < deadline:
            folders = self.result(client, "samples.getFolders")
            if not folders["scanning"]:
                return folders["folders"]
            time.sleep(0.01)
        self.fail("the scan did not finish within 60 s")

    def names(self, client, params: dict | None = None) -> list[str]:  # type: ignore[no-untyped-def]
        return [f["name"] for f in self.result(client, "samples.search", params)["files"]]

    def test_ac1_indexing_5000_files_does_not_block_requests(self) -> None:
        data = tiny_wav()
        for i in range(5000):
            folder = self.samples / f"Pack {i % 10}" / f"Kit {i // 10 % 10}"
            if i < 100:
                folder.mkdir(parents=True, exist_ok=True)
            (folder / f"Kick {i:04}.wav").write_bytes(data)

        client = self.start_engine().connect()
        self.addCleanup(client.close)
        self.result(client, "transport.get")

        latencies: list[float] = []

        def timed(method: str, params: dict | None = None) -> dict:
            start = time.monotonic()
            answer = self.result(client, method, params)
            latencies.append((time.monotonic() - start) * 1000)
            return answer

        start = time.monotonic()
        scanning = timed("samples.addFolder", {"path": str(self.samples)})["scanning"]
        self.assertTrue(scanning)
        while scanning and time.monotonic() - start < 60:
            timed("transport.get")
            scanning = timed("samples.getFolders")["scanning"]
        scan_ms = (time.monotonic() - start) * 1000
        slowest = max(latencies)

        start = time.monotonic()
        found = self.result(client, "samples.search", {"query": "kick 49", "limit": 500})
        search_ms = (time.monotonic() - start) * 1000
        print(
            f"T-148 AC1: indexed in {scan_ms:.0f} ms; slowest of {len(latencies)} requests {slowest:.1f} ms; "
            f"search {search_ms:.1f} ms"
        )
        self.assertEqual(self.result(client, "samples.getFolders")["folders"][0]["fileCount"], 5000)
        self.assertEqual(found["total"], sum("49" in f"{i:04}" for i in range(5000)))
        self.assertLess(slowest, 50)
        self.assertLess(search_ms, 100)

    def test_ac2_ac3_rescan_restart_unicode_and_missing_folder(self) -> None:
        data = tiny_wav()
        (self.samples / "Żółw.wav").write_bytes(data)
        missing = Path(self.tmp.name) / "missing"

        engine = self.start_engine()
        client = engine.connect()
        self.result(client, "samples.addFolder", {"path": str(self.samples)})
        self.result(client, "samples.addFolder", {"path": str(missing)})
        folders = self.wait_for_scan(client)
        self.assertEqual([f["state"] for f in folders], ["ready", "missing"])
        self.assertEqual(self.names(client, {"query": "ŻÓŁW"}), ["Żółw.wav"])

        (self.samples / "Żółw.wav").unlink()
        (self.samples / "Werbel.wav").write_bytes(data)
        self.result(client, "samples.rescan")
        self.wait_for_scan(client)
        self.assertEqual(self.names(client), ["Werbel.wav"])
        client.close()
        engine.stop()

        client = self.start_engine().connect()
        self.addCleanup(client.close)
        self.assertEqual([f["name"] for f in self.wait_for_scan(client)], ["Próbki", "missing"])
        self.assertEqual(self.names(client), ["Werbel.wav"])

    def test_ac2_folders_survive_a_kill_right_after_the_command(self) -> None:
        for i in range(5):
            engine = self.start_engine()
            client = engine.connect()
            self.result(client, "samples.addFolder", {"path": str(self.samples / f"{i}")})
            engine.proc.kill()
            engine.proc.wait(timeout=15)
            client.close()
            engine.stop()
        client = self.start_engine().connect()
        self.addCleanup(client.close)
        folders = self.result(client, "samples.getFolders")["folders"]
        self.assertEqual([f["name"] for f in folders], [f"{i}" for i in range(5)])

    def test_ac2_a_killed_engine_does_not_undo_what_a_second_one_stored_later(self) -> None:
        first = self.start_engine()
        second = self.start_engine("--exit-on-stdin-eof")
        first_client = first.connect()
        second_client = second.connect()
        self.result(first_client, "samples.addFolder", {"path": str(self.samples / "first")})
        time.sleep(0.5)  # the settings file is written, the journal not cleared yet
        first.proc.kill()
        first.proc.wait(timeout=15)
        first_client.close()
        self.result(second_client, "samples.addFolder", {"path": str(self.samples / "second")})
        second_client.close()
        self.assertEqual(second.close_stdin()[0], 0)

        client = self.start_engine().connect()
        self.addCleanup(client.close)
        folders = self.result(client, "samples.getFolders")["folders"]
        self.assertEqual([f["name"] for f in folders], ["second"])

    def test_read_only_connection_cannot_change_the_folders(self) -> None:
        engine = self.start_engine()
        full = engine.connect()
        self.addCleanup(full.close)
        self.result(full, "samples.addFolder", {"path": str(self.samples)})

        reader = engine.connect(path="/?access=read")
        self.addCleanup(reader.close)
        for method in ("samples.addFolder", "samples.removeFolder"):
            self.assertEqual(reader.call(method, {"path": str(self.samples)})["error"]["code"], PERMISSION_DENIED)
        self.result(reader, "samples.rescan")
        self.result(reader, "samples.search")
        self.result(reader, "samples.listSubfolders", {"path": str(self.samples)})
        self.assertEqual(len(self.wait_for_scan(reader)), 1)

    def test_engine_exits_by_itself_after_the_last_folder_was_removed(self) -> None:
        (self.samples / "Kick.wav").write_bytes(tiny_wav())
        engine = self.start_engine("--exit-on-stdin-eof")  # a clean shutdown on Windows too
        client = engine.connect()
        self.result(client, "samples.addFolder", {"path": str(self.samples)})
        self.assertEqual([f["fileCount"] for f in self.wait_for_scan(client)], [1])
        self.assertEqual(self.result(client, "samples.removeFolder", {"path": str(self.samples)})["folders"], [])
        time.sleep(0.5)  # until the library's background thread has nothing left to do
        client.close()

        code, seconds = engine.close_stdin()
        self.assertEqual(code, 0, f"exit code {code} after {seconds:.1f} s (None: still running)")


if __name__ == "__main__":
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    test_rpc_server.ENGINE_EXE = sys.argv.pop(1)
    unittest.main(verbosity=2)
