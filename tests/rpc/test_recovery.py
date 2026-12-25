#!/usr/bin/env python3
"""T-086 AC1 integration tests: autosave and crash recovery against a real `vibe-engine --headless --port 0`.

The engine is killed with SIGKILL (Windows: TerminateProcess, which is equally abrupt) after the last edit, restarted
with the same HOME (so the same settings folder), and the work is offered by recovery.list and brought back by
recovery.restore with the same project.get state.

- test_ac1_kill_2min5s_after_last_edit_with_default_settings: the AC as written: default settings (autosave every
  2 minutes), kill 2 min + 5 s after the last edit. Takes about 2 min 15 s.
- test_ac1_kill_with_short_interval_never_saved_project: the same with intervalSeconds = 1 set through settings.set
  (which must survive the restart), for a project that was never saved.
- test_restore_refuses_to_replace_unsaved_changes: recovery.restore on an engine whose open project has unsaved
  changes (an agent's edits) fails with invalid_params unless discardCurrent is true (review finding #1).
- test_t191_ac1_parent_gone_shutdown_keeps_unsaved_work: --exit-on-stdin-eof after the parent died (nobody reads the
  engine's stdout) is still a clean shutdown with a last recovery copy.

ctest runs the test_ac1 cases as one test (LABELS slow) and the others as another.

Usage: test_recovery.py <path-to-vibe-engine> [unittest args]
"""

from __future__ import annotations

import hashlib
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import test_rpc_server  # noqa: E402
from test_rpc_server import Engine, isolated_env  # noqa: E402
from wsclient import WebSocketClient  # noqa: E402

DEFAULT_INTERVAL_S = 120.0
KILL_MARGIN_S = 5.0  # AC1: 2 min + 5 s


def call(client: WebSocketClient, method: str, params: dict | None = None) -> dict:
    response = client.call(method, params if params is not None else {}, timeout=30)
    if "result" not in response:
        raise AssertionError(f"{method} {params} -> {response}")
    return response["result"]


def state(project: dict) -> dict:
    """project.get without `dirty` (recovered work is dirty by definition) and `audioFolder` (the temporary folder of a
    never-saved project is a new one in every engine)."""
    return {key: value for key, value in project.items() if key not in ("dirty", "audioFolder")}


def kill(engine: Engine) -> None:
    """SIGKILL: no destructor, no clean shutdown, nothing flushed."""
    engine.proc.kill()
    engine.proc.wait(timeout=30)
    engine.stop()  # joins the output pump; the caller's HOME stays


def sha256(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


class RecoveryTests(unittest.TestCase):
    def setUp(self) -> None:
        home = tempfile.TemporaryDirectory(prefix="vibe-recovery-")
        self.addCleanup(home.cleanup)
        self.home = home.name

    def start(self) -> tuple[Engine, WebSocketClient]:
        engine = Engine(home=self.home)
        self.addCleanup(engine.stop)
        client = engine.connect()
        self.addCleanup(client.close)
        return engine, client

    def restart_and_restore(self, expected: dict, entry_name: str, project_path: str | None) -> dict:
        engine, client = self.start()
        entries = call(client, "recovery.list")["entries"]
        self.assertEqual(len(entries), 1, entries)
        entry = entries[0]
        self.assertEqual(entry["name"], entry_name)
        self.assertEqual(entry.get("projectPath"), project_path)
        self.assertEqual(entry["trackCount"], len(expected["tracks"]))

        restored = call(client, "recovery.restore", {"id": entry["id"]})["project"]
        self.assertTrue(restored["dirty"])
        self.assertEqual(state(restored), state(expected))
        self.assertEqual(state(call(client, "project.get")), state(expected))
        # Restored work is the running engine's own session now: not offered again.
        self.assertEqual(call(client, "recovery.list")["entries"], [])
        engine.stop()
        return restored

    def test_ac1_kill_2min5s_after_last_edit_with_default_settings(self) -> None:
        engine, client = self.start()
        self.assertEqual(
            call(client, "settings.get"),
            {"autosave": {"enabled": True, "intervalSeconds": 120, "afterCommands": 25}},
        )
        folder = Path(self.home) / "Song.vibe"
        call(client, "track.create", {"kind": "midi", "name": "Lead"})
        call(client, "project.save", {"path": str(folder)})
        saved_hash = sha256(folder / "project.tracktionedit")

        bass = call(client, "track.create", {"kind": "midi", "name": "Bass"})["track"]["id"]
        call(client, "clip.createMidi", {"trackId": bass, "start": 0, "length": 4})
        call(client, "transport.setTempo", {"tempoBpm": 101})
        last_edit = time.monotonic()
        expected = call(client, "project.get")
        self.assertTrue(expected["dirty"])

        time.sleep(max(0.0, last_edit + DEFAULT_INTERVAL_S + KILL_MARGIN_S - time.monotonic()))
        kill(engine)

        # Autosave wrote only its own copy; the user's project file is as saved.
        self.assertEqual(sha256(folder / "project.tracktionedit"), saved_hash)
        self.restart_and_restore(expected, "Song", str(folder))

    def test_ac1_kill_with_short_interval_never_saved_project(self) -> None:
        engine, client = self.start()
        settings = call(client, "settings.set", {"autosave": {"intervalSeconds": 1, "afterCommands": 0}})
        self.assertEqual(settings["autosave"], {"enabled": True, "intervalSeconds": 1, "afterCommands": 0})

        track = call(client, "track.create", {"kind": "midi", "name": "Keys"})["track"]["id"]
        clip = call(client, "clip.createMidi", {"trackId": track, "start": 2, "length": 4})["clip"]["id"]
        call(client, "notes.add", {"clipId": clip, "notes": [{"pitch": 60, "start": 0, "length": 1, "velocity": 100}]})
        expected = call(client, "project.get")
        time.sleep(1.0 + 1.0 + KILL_MARGIN_S / 2)  # interval + timer tick + margin
        kill(engine)

        engine, client = self.start()
        self.assertEqual(call(client, "settings.get")["autosave"]["intervalSeconds"], 1)  # kept across the restart
        engine.stop()
        self.restart_and_restore(expected, "Untitled", None)

    def test_restore_refuses_to_replace_unsaved_changes(self) -> None:
        engine, client = self.start()
        call(client, "settings.set", {"autosave": {"intervalSeconds": 1}})
        call(client, "track.create", {"kind": "midi", "name": "Rescued"})
        time.sleep(1.0 + 1.0 + KILL_MARGIN_S / 2)
        kill(engine)

        engine, client = self.start()
        call(client, "track.create", {"kind": "audio", "name": "Agent work"})
        before = call(client, "project.get")
        entry = call(client, "recovery.list")["entries"][0]
        self.assertFalse(entry["projectFileNewer"])

        response = client.call("recovery.restore", {"id": entry["id"]}, timeout=30)
        self.assertIn("error", response, response)
        self.assertEqual(response["error"]["data"]["code"], "invalid_params", response)
        self.assertEqual(response["error"]["data"]["path"], "params.discardCurrent", response)
        self.assertEqual(call(client, "project.get"), before)
        self.assertEqual([e["id"] for e in call(client, "recovery.list")["entries"]], [entry["id"]])

        restored = call(client, "recovery.restore", {"id": entry["id"], "discardCurrent": True})["project"]
        self.assertEqual([track["name"] for track in restored["tracks"]], ["Rescued"])
        engine.stop()

    def test_t191_ac1_parent_gone_shutdown_keeps_unsaved_work(self) -> None:
        proc = subprocess.Popen(
            [test_rpc_server.ENGINE_EXE, "--headless", "--port", "0", "--exit-on-stdin-eof"],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            env=isolated_env(self.home),
            text=True,
        )
        self.addCleanup(proc.wait)
        self.addCleanup(proc.kill)  # runs first
        assert proc.stdin is not None and proc.stdout is not None
        port = next(int(line.split("=")[1]) for line in proc.stdout if line.startswith("VIBE_RPC_PORT="))
        client = WebSocketClient("127.0.0.1", port)
        call(client, "track.create", {"kind": "midi", "name": "Unsaved"})
        expected = call(client, "project.get")
        client.close()
        # What the death of the parent does to its pipes: nobody reads stdout any more, and stdin reaches EOF.
        proc.stdout.close()
        proc.stdin.close()
        self.assertEqual(proc.wait(timeout=30), 0, "clean exit")
        self.restart_and_restore(expected, "Untitled", None)


if __name__ == "__main__":
    if len(sys.argv) < 2:
        print(__doc__, file=sys.stderr)
        sys.exit(2)
    test_rpc_server.ENGINE_EXE = sys.argv.pop(1)
    unittest.main()
