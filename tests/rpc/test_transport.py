#!/usr/bin/env python3
"""T-016 integration tests: transport over JSON-RPC against a real `vibe-engine --headless --port 0`
(real-time null audio device, T-090).

Usage: test_transport.py <path-to-vibe-engine> [unittest args]
"""

from __future__ import annotations

import sys
import time
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import test_rpc_server  # noqa: E402
from test_rpc_server import Engine, registered  # noqa: E402
from wsclient import WebSocketClient  # noqa: E402

# AC1 timing tolerance: the playhead must advance by the elapsed wall-clock time +- this fraction (plus the
# time between two RPC round trips, which bounds the measurement error).
TOLERANCE = 0.10


class TransportTests(unittest.TestCase):
    engine: Engine

    @classmethod
    def setUpClass(cls) -> None:
        cls.engine = Engine()

    @classmethod
    def tearDownClass(cls) -> None:
        cls.engine.stop()

    def setUp(self) -> None:
        self.client = self.engine.connect()
        self.addCleanup(self.client.close)
        self.result("project.new")
        # The project.changed broadcast follows the response; wait for it so that an observer connected by
        # a test cannot receive it (see test_rpc_server.RpcServerTests.setUp).
        notification = self.client.recv_json()
        self.assertEqual(notification.get("method"), "project.changed", notification)

    def result(self, method: str, params: dict | None = None, client: WebSocketClient | None = None) -> dict:
        response = (client or self.client).call(method, params if params is not None else {})
        self.assertIn("result", response, f"{method} {params} -> {response}")
        return response["result"]

    @staticmethod
    def next_project_changed(client: WebSocketClient) -> dict:
        """The next project.changed notification, skipping mixer.meters (T-050)."""
        while True:
            message = client.recv_json()
            if message.get("method") != "mixer.meters":
                return message

    def timed_get(self) -> tuple[dict, float]:
        """transport.get plus the wall-clock midpoint of the round trip."""
        before = time.monotonic()
        state = self.result("transport.get")
        return state, (before + time.monotonic()) / 2

    def assert_advanced(self, start: tuple[dict, float], end: tuple[dict, float]) -> None:
        advanced = end[0]["positionSeconds"] - start[0]["positionSeconds"]
        elapsed = end[1] - start[1]
        print(f"T-016 AC1 RPC measurement: wall {elapsed:.4f} s, position advanced {advanced:.4f} s")
        self.assertAlmostEqual(advanced, elapsed, delta=TOLERANCE * elapsed)

    def test_ac1_position_advances_while_playing_and_not_after_pause(self) -> None:
        self.result("transport.setTempo", {"tempoBpm": 120})
        state = self.result("transport.play")
        self.assertTrue(state["playing"])
        time.sleep(0.3)  # warm-up

        start = self.timed_get()
        self.assertTrue(start[0]["playing"])
        time.sleep(1.5)
        end = self.timed_get()
        self.assertTrue(end[0]["playing"])
        self.assert_advanced(start, end)
        # 120 BPM = 2 beats per second.
        self.assertAlmostEqual(end[0]["position"], 2 * end[0]["positionSeconds"], delta=1e-6)

        stopped = self.result("transport.pause")
        self.assertFalse(stopped["playing"])
        self.assertGreaterEqual(stopped["position"], end[0]["position"])
        time.sleep(0.5)
        later = self.result("transport.get")
        self.assertFalse(later["playing"])
        self.assertEqual(later["position"], stopped["position"])

    def test_track_create_during_playback_does_not_stop_the_transport(self) -> None:
        self.result("transport.play")
        time.sleep(0.2)
        start = self.timed_get()
        # `playing` is the real play-head state (false when the play head stopped), and the position must keep
        # moving across the playback-graph rebuilds each new track triggers.
        for i in range(4):
            before = self.timed_get()
            track = self.result("track.create", {"kind": "midi"})["track"]
            self.result("clip.createMidi", {"trackId": track["id"], "start": 0, "length": 4})
            for _ in range(5):
                time.sleep(0.05)
                self.assertTrue(self.result("transport.get")["playing"], f"stopped after track {i}")
            after = self.timed_get()
            moved = after[0]["positionSeconds"] - before[0]["positionSeconds"]
            self.assertGreaterEqual(moved, 0.5 * (after[1] - before[1]), f"position stalled after track {i}")
        time.sleep(1.0)
        end = self.timed_get()
        self.assertTrue(end[0]["playing"])
        self.assert_advanced(start, end)
        self.result("transport.stop")

    def test_t091_ac2_headless_engine_reports_the_null_audio_output(self) -> None:
        # vibe-engine --headless never registers or opens a system audio device (T-091 AC2): the only device is
        # the real-time null device at 48 kHz / 256 samples.
        state = self.result("transport.get")
        self.assertEqual(
            state["audioOutput"],
            {
                "name": "Null Output (real-time)",
                "type": "Vibe Null",
                "sampleRate": 48000,
                "bufferSize": 256,
                "isNull": True,
            },
        )
        # Every transport command reports it.
        self.assertTrue(self.result("transport.setPosition", {"position": 0})["audioOutput"]["isNull"])

    def test_play_and_stop_broadcast_project_changed_and_are_not_undoable(self) -> None:
        observer = registered(self.engine.connect())
        self.addCleanup(observer.close)
        self.result("transport.play")
        self.result("transport.pause")
        self.result("transport.stop")
        # mixer.meters notifications (T-050) may arrive while playing; only project.changed matters here.
        causes = [self.next_project_changed(observer)["params"]["cause"] for _ in range(3)]
        self.assertEqual(causes, ["transport.play", "transport.pause", "transport.stop"])
        self.assertEqual(self.result("edit.undo"), {"applied": False})

    def test_set_metronome_broadcasts_project_changed_and_is_not_undoable(self) -> None:
        """T-072: transport.setMetronome over RPC (mutates: true, not undoable), reported by transport.get."""
        self.assertEqual(
            self.result("transport.get")["metronome"], {"enabled": False, "countInBars": 0, "levelDb": -6}
        )
        observer = registered(self.engine.connect())
        self.addCleanup(observer.close)
        state = self.result("transport.setMetronome", {"enabled": True, "countInBars": 2, "levelDb": -3})
        self.assertEqual(state["metronome"], {"enabled": True, "countInBars": 2, "levelDb": -3})
        self.assertEqual(self.next_project_changed(observer)["params"]["cause"], "transport.setMetronome")
        self.assertEqual(self.result("transport.get")["metronome"], state["metronome"])
        self.assertEqual(self.result("edit.undo"), {"applied": False})
        self.assertFalse(self.result("project.get")["dirty"])

    def test_set_position_tempo_time_signature_and_loop(self) -> None:
        state = self.result("transport.setPosition", {"position": 8})
        self.assertEqual(state["position"], 8)
        self.assertAlmostEqual(state["positionSeconds"], 4.0)
        state = self.result("transport.setTempo", {"tempoBpm": 60})
        self.assertEqual(state["position"], 8)  # the playhead keeps its beat
        self.assertAlmostEqual(state["positionSeconds"], 8.0)
        state = self.result("transport.setTimeSignature", {"numerator": 3, "denominator": 4})
        self.assertEqual(state["timeSignature"], {"numerator": 3, "denominator": 4})
        state = self.result("transport.setLoop", {"enabled": True, "start": 4, "length": 8})
        self.assertEqual(state["loop"], {"enabled": True, "start": 4, "length": 8})
        project = self.result("project.get")
        self.assertEqual(project["tempoBpm"], 60)
        self.assertEqual(project["loop"], state["loop"])
        for expected in ("transport.setLoop", "transport.setTimeSignature", "transport.setTempo"):
            self.assertEqual(self.result("edit.undo"), {"applied": True, "description": expected})
        self.assertEqual(self.result("edit.undo"), {"applied": False})

        error = self.client.call("transport.setLoop", {"length": 0.1})["error"]
        self.assertEqual(error["code"], -32602)
        self.assertEqual(error["data"]["path"], "params.length")


def main() -> int:
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    test_rpc_server.ENGINE_EXE = sys.argv.pop(1)
    result = unittest.main(exit=False, verbosity=2).result
    return 0 if result.wasSuccessful() else 1


if __name__ == "__main__":
    sys.exit(main())
