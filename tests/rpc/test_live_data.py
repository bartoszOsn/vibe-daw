#!/usr/bin/env python3
"""T-127 integration test: live.data over JSON-RPC against a real `vibe-engine --headless --port 0` (real-time null
audio device), with a client that stops reading. It must miss messages instead of collecting old ones (or being
disconnected for them), and get current data again once it reads.

Usage: test_live_data.py <path-to-vibe-engine> [unittest args]
"""

from __future__ import annotations

import json
import socket
import sys
import time
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import test_rpc_server  # noqa: E402
from test_rpc_server import MIB, Engine  # noqa: E402

LIVE = "live.data"
STALL_S = 3.0
BINS = 240


class LiveDataTests(unittest.TestCase):
    # Not imported by name: unittest would run that class here too.
    BIG_PROJECT_TRACKS = test_rpc_server.StalledClientTests.BIG_PROJECT_TRACKS
    BATCH_BYTES = test_rpc_server.StalledClientTests.BATCH_BYTES
    load_big_project = test_rpc_server.StalledClientTests.load_big_project
    pump_notifications = test_rpc_server.StalledClientTests.pump_notifications

    def setUp(self) -> None:
        self.engine = Engine()
        self.addCleanup(self.engine.stop)

    def test_client_that_does_not_read_misses_messages_and_stays_connected(self) -> None:
        self.load_big_project()
        # A small receive buffer: the engine's queue for this client fills up soon.
        stalled = self.engine.connect(receive_buffer=65536)
        self.addCleanup(stalled.close)
        reader = self.engine.connect()
        self.addCleanup(reader.close)

        track = reader.call("project.get")["result"]["tracks"][0]["id"]
        self.assertIn("result", reader.call("device.addInstrument", {"trackId": track}))
        # Again without an undo history, which the traffic below (edit.undo) would undo.
        path = str(Path(self.engine.home) / "live.vibe")
        for method in ("project.save", "project.open"):
            self.assertIn("result", reader.call(method, {"path": path}))
        for client in (stalled, reader):
            answer = client.call("live.watch", {"trackId": "master"})
            self.assertEqual(len(answer["result"]["frequencies"]), BINS)

        # `stalled` stops reading; other traffic fills its buffers and its queue in the engine (it stays connected).
        self.pump_notifications(self.connect_worker(), 6 * MIB)
        # Live notes last at most 30 s and end when the transport changes.
        self.assertIn("result", reader.call("track.noteOn", {"trackId": track, "pitch": 69}))
        self.assertEqual(self.live_messages(reader, 0.5)[-1]["trackId"], "master")
        received = self.live_messages(reader, STALL_S)
        self.assertGreater(len(received), STALL_S * 15)
        self.assertGreater(max(received[-1]["output"]["spectrum"]), -60)
        self.assertTrue(all(len(json.dumps(m)) < 2500 for m in received), "message size")

        # It reads again: everything sent meanwhile, then current data.
        stalled.sock.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 4 * MIB)
        request = 1000
        stalled.send_json({"jsonrpc": "2.0", "id": request, "method": "project.get"})
        late = 0
        while True:
            message = stalled.recv_json()
            if message.get("id") == request:
                break
            if message.get("method") == LIVE and max(message["params"]["output"]["spectrum"]) > -60:
                late += 1
        print(f"\n  reader: {len(received)} live.data in {STALL_S} s, stalled client: {late}", file=sys.stderr)
        self.assertLess(late, len(received) / 2)
        current = self.live_messages(stalled, 1.0)
        self.assertGreater(len(current), 10)
        self.assertGreater(max(current[-1]["output"]["spectrum"]), -60)

    def connect_worker(self) -> test_rpc_server.WebSocketClient:
        worker = self.engine.connect()
        self.addCleanup(worker.close)
        return worker

    @staticmethod
    def live_messages(client: test_rpc_server.WebSocketClient, seconds: float) -> list[dict]:
        """The live.data messages that arrive within `seconds`."""
        messages = []
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline:
            message = client.recv_json()
            if message.get("method") == LIVE:
                messages.append(message["params"])
        return messages


def main() -> int:
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    test_rpc_server.ENGINE_EXE = sys.argv.pop(1)
    result = unittest.main(exit=False, verbosity=2).result
    return 0 if result.wasSuccessful() else 1


if __name__ == "__main__":
    sys.exit(main())
