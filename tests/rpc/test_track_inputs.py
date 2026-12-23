#!/usr/bin/env python3
"""T-071 integration test: track input monitoring over RPC against `vibe-engine --headless --test-devices`.

AC2: an audio track with the test audio input (--test-audio-input WAV) and monitor "in" shows the input in its meter
(mixer.getMeters) while the transport is stopped; with monitor "off" it is silent.

Usage: test_track_inputs.py <path-to-vibe-engine> [unittest args]
"""

from __future__ import annotations

import math
import struct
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

TIMEOUT_S = 10.0


def write_wav(path: Path) -> None:
    """1 s of a 440 Hz sine at -6 dBFS, 48 kHz stereo 16-bit."""
    with wave.open(str(path), "wb") as wav:
        wav.setnchannels(2)
        wav.setsampwidth(2)
        wav.setframerate(48000)
        frames = bytearray()
        for i in range(48000):
            value = int(16384 * math.sin(2 * math.pi * 440 * i / 48000))
            frames += struct.pack("<hh", value, value)
        wav.writeframes(bytes(frames))


class TrackInputMonitoringTests(unittest.TestCase):
    def setUp(self) -> None:
        self._dir = tempfile.TemporaryDirectory(prefix="vibe-t071-")
        self.addCleanup(self._dir.cleanup)
        home = Path(self._dir.name) / "home"
        home.mkdir()
        wav = Path(self._dir.name) / "input.wav"
        write_wav(wav)
        engine = Engine(["--test-devices", "--test-audio-input", str(wav)], home=str(home))
        self.addCleanup(engine.stop)
        self.client: WebSocketClient = engine.connect()
        self.addCleanup(self.client.close)

    def result(self, method: str, params: dict | None = None) -> dict:
        response = self.client.call(method, params if params is not None else {})
        self.assertIn("result", response, f"{method} {params} -> {response}")
        return response["result"]

    def peak(self, track_id: str) -> float:
        meters = self.result("mixer.getMeters")["tracks"]
        return next(m["peakDb"] for m in meters if m["trackId"] == track_id)

    def wait_for(self, condition, what: str) -> None:
        deadline = time.monotonic() + TIMEOUT_S
        while not condition():
            if time.monotonic() > deadline:
                self.fail(f"timed out waiting for {what}")
            time.sleep(0.05)

    def test_ac2_monitor_in_makes_the_test_input_audible_in_the_track_meter_while_stopped(self) -> None:
        self.result("project.new")
        track = self.result("track.create", {"kind": "audio"})["track"]["id"]
        channels = self.result("audio.getDevices")["current"]["inputChannels"]
        self.assertEqual(channels, ["Test In 1", "Test In 2"])

        set_input = self.result("track.setInput", {"trackId": track, "audioChannels": channels})
        self.assertEqual(set_input["track"]["input"], {"audioChannels": channels, "available": True})
        self.assertEqual(set_input["track"]["monitor"], "auto")
        self.assertFalse(set_input["track"]["armed"])

        monitor = self.result("track.setMonitor", {"trackId": track, "monitor": "in"})
        self.assertEqual(monitor["track"]["monitor"], "in")
        self.wait_for(lambda: self.peak(track) > -7.0, "the input in the track meter")
        self.assertLess(self.peak(track), -5.0)
        self.assertFalse(self.result("transport.get")["playing"])
        self.assertEqual(
            next(t for t in self.result("project.get")["tracks"] if t["id"] == track)["monitor"], "in"
        )

        self.result("track.setMonitor", {"trackId": track, "monitor": "off"})
        self.wait_for(lambda: self.peak(track) < -100.0, "silence with monitor off")


def main() -> int:
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    test_rpc_server.ENGINE_EXE = sys.argv.pop(1)
    result = unittest.main(exit=False, verbosity=2).result
    return 0 if result.wasSuccessful() else 1


if __name__ == "__main__":
    sys.exit(main())
