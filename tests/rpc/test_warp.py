#!/usr/bin/env python3
"""T-132 integration tests of audio warp against real `vibe-engine --headless --port 0` processes.

- test_quit_*: the engine ends soon after a quit request while a render runs, a render waits for stretched audio, or audio
  is stretched. A render used to wait forever once the message loop had quit.
- test_quit_during_a_join (T-121): the same for clip.join, which renders inside its command.
- test_abandoned_join_files (T-121): the file a killed engine was rendering a join into is deleted at the next start
  (unsaved project) or when its project is opened, that of a running engine is not.
- test_stale_folders: stretched copies left by a killed engine are deleted by the next one, those of a running engine
  are not.

Usage: test_warp.py <path-to-vibe-engine> [unittest args]
"""

from __future__ import annotations

import sys
import tempfile
import time
import unittest
import wave
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import test_rpc_server  # noqa: E402
from test_rpc_server import Engine  # noqa: E402
from wsclient import WebSocketClient  # noqa: E402

FOLDERS = "vibe-stretched-*"


def call(client: WebSocketClient, method: str, params: dict | None = None) -> dict:
    response = client.call(method, params if params is not None else {}, timeout=60)
    if "result" not in response:
        raise AssertionError(f"{method} {params} -> {response}")
    return response["result"]


def write_wav(path: Path, seconds: int) -> None:
    """16-bit stereo at 48 kHz: a quiet sawtooth."""
    period = b"".join((((i * 40) % 8000) - 4000).to_bytes(2, "little", signed=True) * 2 for i in range(48000))
    with wave.open(str(path), "wb") as out:
        out.setnchannels(2)
        out.setsampwidth(2)
        out.setframerate(48000)
        for _ in range(seconds):
            out.writeframes(period)


class WarpProcessTest(unittest.TestCase):
    def setUp(self) -> None:
        self._home = tempfile.TemporaryDirectory(prefix="vibe-warp-", ignore_cleanup_errors=True)
        self.addCleanup(self._home.cleanup)
        self.home = Path(self._home.name)

    def start(self) -> tuple[Engine, WebSocketClient]:
        engine = Engine(["--exit-on-stdin-eof"], home=str(self.home))
        self.addCleanup(engine.stop)
        client = engine.connect()
        self.addCleanup(client.close)
        return engine, client

    def warped_clip(self, client: WebSocketClient, seconds: int) -> str:
        source = self.home / f"source{seconds}.wav"
        if not source.exists():
            write_wav(source, seconds)
        call(client, "project.new", {"tempoBpm": 90})
        track = call(client, "track.create", {"kind": "audio"})["track"]["id"]
        clip = call(client, "clip.importAudio", {"trackId": track, "filePath": str(source), "start": 0})["clip"]["id"]
        warp = call(client, "clip.setWarp", {"clipId": clip, "enabled": True, "sourceBpm": 120})["clip"]["warp"]
        self.assertEqual(warp, {"sourceBpm": 120, "state": "stretching"})
        return clip

    def wait_until_ready(self, client: WebSocketClient) -> None:
        deadline = time.monotonic() + 60
        while (state := call(client, "project.get")["tracks"][0]["clips"][0]["warp"]["state"]) != "ready":
            self.assertEqual(state, "stretching")
            self.assertLess(time.monotonic(), deadline, "the stretch did not finish")
            time.sleep(0.05)

    def assert_quits(self, engine: Engine) -> None:
        code, seconds = engine.close_stdin()
        self.assertEqual(code, 0, "".join(engine.output)[-4000:])
        print(f"exit after {seconds:.2f} s")

    def folders(self) -> list[Path]:
        return sorted(self.home.glob(FOLDERS))

    def test_quit_during_a_render(self) -> None:
        engine, client = self.start()
        call(client, "track.create", {"kind": "midi"})
        target = self.home / "long.wav"
        client.send_json({"jsonrpc": "2.0", "id": 900, "method": "project.render",
                          "params": {"path": str(target), "start": 0, "end": 40000}})
        time.sleep(1.5)
        self.assertTrue(list(self.home.glob(".long*.wav")), "the render has not started")
        self.assert_quits(engine)
        self.assertFalse(target.exists())
        self.assertEqual(list(self.home.glob(".long*.wav")), [])

    def test_quit_while_a_render_waits_for_stretched_audio(self) -> None:
        engine, client = self.start()
        self.warped_clip(client, 120)
        client.send_json({"jsonrpc": "2.0", "id": 900, "method": "project.render",
                          "params": {"path": str(self.home / "warped.wav")}})
        time.sleep(1)
        self.assert_quits(engine)
        self.assertEqual(self.folders(), [])

    def test_quit_during_a_join(self) -> None:  # T-121
        engine, client = self.start()
        source = self.home / "source.wav"
        write_wav(source, 5)
        track = call(client, "track.create", {"kind": "audio"})["track"]["id"]
        clips = [call(client, "clip.importAudio", {"trackId": track, "filePath": str(source), "start": start})
                 ["clip"]["id"] for start in (0, 3400)]
        client.send_json({"jsonrpc": "2.0", "id": 900, "method": "clip.join", "params": {"clipIds": clips}})
        deadline = time.monotonic() + 30
        while not list(self.home.rglob("join-*.wav")):
            self.assertLess(time.monotonic(), deadline, "the join has not started")
            time.sleep(0.02)
        time.sleep(0.5)
        self.assert_quits(engine)
        self.assertEqual(list(self.home.rglob("join-*.wav")), [])

    def test_abandoned_join_files(self) -> None:  # T-121
        source = self.home / "source.wav"
        write_wav(source, 5)
        saved = self.home / "song.vibe"

        def joining(folder: Path | None) -> tuple[Engine, WebSocketClient, Path]:
            engine, client = self.start()
            before = set(self.home.rglob("join-*.wav"))
            if folder is not None and folder.exists():
                call(client, "project.open", {"path": str(folder)})
                clips = [clip["id"] for clip in call(client, "project.get")["tracks"][0]["clips"]]
            else:
                track = call(client, "track.create", {"kind": "audio"})["track"]["id"]
                clips = [call(client, "clip.importAudio",
                              {"trackId": track, "filePath": str(source), "start": start})["clip"]["id"]
                         for start in (0, 3400)]
                if folder is not None:
                    call(client, "project.save", {"path": str(folder)})
            client.send_json({"jsonrpc": "2.0", "id": 900, "method": "clip.join", "params": {"clipIds": clips}})
            deadline = time.monotonic() + 30
            while not (new := set(self.home.rglob("join-*.wav")) - before):
                self.assertLess(time.monotonic(), deadline, "the join has not started")
                time.sleep(0.02)
            return engine, client, new.pop()

        def kill(engine: Engine) -> None:
            engine.proc.kill()
            engine.proc.wait(timeout=30)

        crashed, _, unsaved_file = joining(None)
        kill(crashed)
        crashed, _, saved_file = joining(saved)
        self.assertFalse(unsaved_file.exists(), "the next engine deletes the file of an unsaved project")
        self.assertEqual(saved_file.parent, saved / "audio")
        kill(crashed)
        self.assertTrue(saved_file.exists())

        running, _, live_file = joining(saved)
        self.assertFalse(saved_file.exists(), "deleted when its project is opened")
        third, client = self.start()
        call(client, "project.open", {"path": str(saved)})
        self.assertTrue(live_file.exists(), "the file of a running engine stays")
        self.assert_quits(third)
        self.assert_quits(running)
        self.assertEqual(list(self.home.rglob("join-*.wav")), [])

    def test_stale_folders(self) -> None:
        crashed, client = self.start()
        self.warped_clip(client, 5)
        self.wait_until_ready(client)
        [stale] = self.folders()
        self.assertTrue(list(stale.glob("*.wav")))
        crashed.proc.kill()
        crashed.proc.wait(timeout=30)
        self.assertEqual(self.folders(), [stale])

        running, client = self.start()
        self.assertEqual(self.folders(), [], "the next engine deletes the folder of the crashed one")
        self.warped_clip(client, 5)
        self.wait_until_ready(client)
        [live] = self.folders()

        third, _ = self.start()
        self.assertEqual(self.folders(), [live], "the folder of a running engine stays")
        self.assertTrue(list(live.glob("*.wav")))
        self.assert_quits(third)
        self.assertEqual(self.folders(), [live])
        self.assert_quits(running)
        self.assertEqual(self.folders(), [])


if __name__ == "__main__":
    if len(sys.argv) < 2:
        print(__doc__)
        sys.exit(2)
    test_rpc_server.ENGINE_EXE = sys.argv[1]
    unittest.main(argv=[sys.argv[0], *sys.argv[2:]], verbosity=2)
