#!/usr/bin/env python3
"""T-050 integration tests: level meters (mixer.getMeters) and the mixer.meters notification over JSON-RPC
against a real `vibe-engine --headless --port 0` (real-time null audio device, T-090).

AC1: during playback of a synth clip the playing track's meter peak is > -30 dBFS, a silent track reads below
     -100 dBFS (timing tolerance: the levels are sampled over up to 2 s).
AC2: mixer.meters notifications arrive at 15-30 Hz while playing and stop within 500 ms after stop.

Usage: test_meters.py <path-to-vibe-engine> [unittest args]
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

METERS = "mixer.meters"
FLOOR_DB = -160


class MeterTests(unittest.TestCase):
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
        self.result("project.new", {"tempoBpm": 120})
        self.addCleanup(lambda: self.client.call("transport.stop"))

    def result(self, method: str, params: dict | None = None) -> dict:
        response = self.client.call(method, params if params is not None else {})
        self.assertIn("result", response, f"{method} {params} -> {response}")
        return response["result"]

    def make_synth_and_silent_tracks(self) -> tuple[str, str]:
        synth = self.result("track.create", {"kind": "midi"})["track"]["id"]
        self.result("device.addInstrument", {"trackId": synth})
        clip = self.result("clip.createMidi", {"trackId": synth, "start": 0, "length": 32})["clip"]["id"]
        notes = [{"pitch": 60, "start": beat, "length": 0.9, "velocity": 100} for beat in range(32)]
        self.result("notes.add", {"clipId": clip, "notes": notes})
        silent = self.result("track.create", {"kind": "midi"})["track"]["id"]
        self.result("device.addInstrument", {"trackId": silent})
        return synth, silent

    @staticmethod
    def track_peak(meters: dict, track_id: str) -> float:
        for meter in meters["tracks"]:
            if meter["trackId"] == track_id:
                return meter["peakDb"]
        raise AssertionError(f"no meter for {track_id} in {meters}")

    def test_ac1_playing_synth_track_is_loud_and_silent_track_reads_minus_inf(self) -> None:
        synth, silent = self.make_synth_and_silent_tracks()
        stopped = self.result("mixer.getMeters")
        self.assertEqual([m["trackId"] for m in stopped["tracks"]], [synth, silent])
        self.assertEqual(stopped["master"]["peakDb"], FLOOR_DB)

        self.result("transport.play")
        loudest_synth = loudest_silent = loudest_master = FLOOR_DB
        deadline = time.monotonic() + 2.0
        while time.monotonic() < deadline and (loudest_synth <= -30 or loudest_master <= -30):
            time.sleep(0.05)
            meters = self.result("mixer.getMeters")
            loudest_synth = max(loudest_synth, self.track_peak(meters, synth))
            loudest_silent = max(loudest_silent, self.track_peak(meters, silent))
            loudest_master = max(loudest_master, meters["master"]["peakDb"])
        print(f"T-050 AC1 RPC: synth {loudest_synth:.1f} dBFS, silent {loudest_silent:.1f} dBFS, "
              f"master {loudest_master:.1f} dBFS")
        self.assertGreater(loudest_synth, -30)
        self.assertLess(loudest_silent, -100)
        self.assertGreater(loudest_master, -30)
        self.result("transport.stop")

    def test_ac2_notifications_at_15_to_30_hz_while_playing_and_none_500_ms_after_stop(self) -> None:
        synth, silent = self.make_synth_and_silent_tracks()
        observer = registered(self.engine.connect())
        self.addCleanup(observer.close)

        # Nothing while stopped.
        self.assert_no_meters(observer, 0.5)

        self.result("transport.play")
        time.sleep(0.3)  # warm-up
        self.drain(observer)

        window = 2.0
        start = time.monotonic()
        received: list[dict] = []
        while (remaining := start + window - time.monotonic()) > 0:
            try:
                message = observer.recv_json(timeout=remaining)
            except TimeoutError:
                break
            if message.get("method") == METERS:
                received.append(message)
        rate = len(received) / window
        print(f"T-050 AC2 RPC: {len(received)} mixer.meters notifications in {window} s = {rate:.1f} Hz")
        self.assertGreaterEqual(rate, 15)
        self.assertLessEqual(rate, 30)
        for message in received:
            self.assertEqual(set(message), {"jsonrpc", "method", "params"}, message)  # no id: a notification
            self.assertEqual(set(message["params"]), {"tracks", "master"})
        # The notification carries the levels (AC1 through the notification as well).
        self.assertGreater(max(self.track_peak(m["params"], synth) for m in received), -30)
        self.assertLess(max(self.track_peak(m["params"], silent) for m in received), -100)

        self.result("transport.stop")
        stopped_at = time.monotonic()
        last_meters = None
        quiet_until = stopped_at + 1.5
        while (remaining := quiet_until - time.monotonic()) > 0:
            try:
                message = observer.recv_json(timeout=remaining)
            except TimeoutError:
                break
            if message.get("method") == METERS:
                last_meters = time.monotonic() - stopped_at
        if last_meters is not None:
            print(f"T-050 AC2 RPC: last mixer.meters {last_meters * 1000:.0f} ms after stop")
        self.assertTrue(last_meters is None or last_meters < 0.5, f"mixer.meters {last_meters} s after stop")

    def test_mixer_meters_are_a_read_only_query(self) -> None:
        read = registered(WebSocketClient("127.0.0.1", self.engine.port, path="/?access=read"))
        self.addCleanup(read.close)
        response = read.call("mixer.getMeters", {})
        self.assertIn("result", response, response)
        meters = response["result"]
        self.assertEqual(set(meters), {"tracks", "master"})
        self.assertEqual(meters["tracks"], [])  # the new project of setUp has no tracks
        self.assertEqual(len(meters["master"]["channels"]), 2)

    def assert_no_meters(self, client: WebSocketClient, seconds: float) -> None:
        end = time.monotonic() + seconds
        while (remaining := end - time.monotonic()) > 0:
            try:
                message = client.recv_json(timeout=remaining)
            except TimeoutError:
                return
            self.assertNotEqual(message.get("method"), METERS, message)

    @staticmethod
    def drain(client: WebSocketClient) -> None:
        while True:
            try:
                client.recv_json(timeout=0.01)
            except TimeoutError:
                return


def main() -> int:
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    test_rpc_server.ENGINE_EXE = sys.argv.pop(1)
    result = unittest.main(exit=False, verbosity=2).result
    return 0 if result.wasSuccessful() else 1


if __name__ == "__main__":
    sys.exit(main())
