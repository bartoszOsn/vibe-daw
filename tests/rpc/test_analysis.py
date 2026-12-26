#!/usr/bin/env python3
"""T-063 AC4 integration test: `analysis.analyze` over JSON-RPC against a real `vibe-engine --headless --port 0`.

The command is available on full and read-only connections, returns levels, bands and a spectrogram PNG (path in the
engine-owned temp folder, plus base64 on request), maps errors to invalid_params, and never broadcasts
`project.changed` (it is a query, `mutates: false`). The spectrogram folder is deleted when the engine exits.

Usage: test_analysis.py <path-to-vibe-engine> [unittest args]
"""

from __future__ import annotations

import base64
import os
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import test_rpc_server  # noqa: E402
from test_rpc_server import Engine, registered  # noqa: E402
from wsclient import WebSocketClient  # noqa: E402

INVALID_PARAMS = -32602
QUIET_S = 0.5
PNG_SIGNATURE = b"\x89PNG\r\n\x1a\n"
BANDS = ["sub", "bass", "lowMid", "mid", "upperMid", "presence", "air"]


class AnalysisTests(unittest.TestCase):
    engine: Engine

    def setUp(self) -> None:
        self.engine = Engine()
        self.addCleanup(self.engine.stop)

    def connect(self, path: str = "/") -> WebSocketClient:
        client = WebSocketClient("127.0.0.1", self.engine.port, path=path)
        self.addCleanup(client.close)
        return client

    def result(self, client: WebSocketClient, method: str, params: dict | None = None) -> dict:
        response = client.call(method, params if params is not None else {}, timeout=60)
        self.assertIn("result", response, f"{method} {params} -> {response}")
        return response["result"]

    def drain_changed(self, client: WebSocketClient) -> None:
        message = client.recv_json()
        self.assertEqual(message.get("method"), "project.changed", message)

    def make_project(self, client: WebSocketClient) -> list[str]:
        """Two synth tracks with a 4-bar clip each (C3 on every beat, G4 every other beat); returns the track ids."""
        self.result(client, "project.new")
        self.drain_changed(client)
        ids = []
        for name, pitch, every in (("A", 48, 1), ("B", 67, 2)):
            track = self.result(client, "track.create", {"kind": "midi", "name": name})["track"]["id"]
            self.drain_changed(client)
            self.result(client, "device.addInstrument", {"trackId": track})
            self.drain_changed(client)
            clip = self.result(client, "clip.createMidi", {"trackId": track, "start": 0, "length": 16})["clip"]["id"]
            self.drain_changed(client)
            notes = [{"pitch": pitch, "start": b, "length": every / 2, "velocity": 100} for b in range(0, 16, every)]
            self.result(client, "notes.add", {"clipId": clip, "notes": notes})
            self.drain_changed(client)
            ids.append(track)
        return ids

    def test_ac4_analyze_over_rpc_sends_no_project_changed(self) -> None:
        full = self.connect()
        ids = self.make_project(full)
        observer = registered(self.connect())
        read = registered(self.connect("/?access=read"))
        before = self.result(full, "project.get")
        history = self.result(full, "edit.getHistory")

        result = self.result(full, "analysis.analyze", {"spectrogram": {"width": 512, "height": 256, "base64": True}})
        self.assertEqual(result["target"], "master")
        self.assertNotIn("trackIds", result)
        self.assertEqual((result["start"], result["end"]), (0, 16))
        self.assertAlmostEqual(result["durationSeconds"], 8.0, places=9)
        self.assertEqual(result["sampleRate"], 48000)
        levels = result["levels"]
        self.assertGreater(levels["integratedLufs"], -40)
        self.assertEqual(len(levels["channels"]), 2)
        self.assertGreaterEqual(levels["truePeakDb"], levels["samplePeakDb"])
        self.assertEqual([band["name"] for band in result["spectrum"]["bands"]], BANDS)
        self.assertGreater(result["spectrum"]["centroidHz"], 0)
        # T-064: a plain-English description of the numbers (loudness first, then peaks, spectrum, stereo).
        description = result["description"]
        self.assertIsInstance(description, str)
        self.assertTrue(description.startswith("Integrated loudness "), description)
        self.assertIn("Spectrum: ", description)
        self.assertIn("Stereo: ", description)
        self.assertLessEqual(len(description), 600)

        image = result["spectrogram"]
        self.assertEqual((image["width"], image["height"]), (512, 256))
        png = Path(image["path"])
        self.assertTrue(png.is_absolute())
        data = png.read_bytes()
        self.assertTrue(data.startswith(PNG_SIGNATURE))
        self.assertEqual(image["byteSize"], len(data))
        self.assertEqual(base64.b64decode(image["base64"]), data)
        # Engine-owned temp folder (TMPDIR of the engine process), not the caller's.
        self.assertTrue(png.parent.name.startswith("vibe-analysis-"), png)
        self.assertEqual(png.parent.parent.resolve(), Path(self.engine.home).resolve())

        # A read-only connection may analyse too (track set, custom range, no spectrogram).
        tracks = self.result(read, "analysis.analyze", {"target": "tracks", "trackIds": ids, "start": 4, "end": 8})
        self.assertEqual(tracks["trackIds"], ids)
        self.assertNotIn("spectrogram", tracks)
        self.assertTrue(tracks["description"].startswith("Integrated loudness "), tracks["description"])

        # T-064: a range of silence (after the clips) is described as silent.
        silent = self.result(read, "analysis.analyze", {"start": 32, "end": 36})
        self.assertTrue(silent["description"].startswith("Silent: "), silent["description"])

        # Nothing changed, so nobody received project.changed.
        full.expect_nothing(QUIET_S)
        observer.expect_nothing(QUIET_S)
        read.expect_nothing(QUIET_S)
        self.assertEqual(self.result(full, "project.get"), before)
        self.assertEqual(self.result(full, "edit.getHistory"), history)

        # The engine deletes its analysis folder when it exits (SIGTERM = clean shutdown; Windows has no SIGTERM
        # delivery to console apps, TerminateProcess skips all cleanup).
        if os.name == "nt":
            return
        code, _ = self.engine.terminate()
        self.assertEqual(code, 0, "".join(self.engine.output))
        self.assertFalse(png.parent.exists(), png.parent)

    def test_t150_masking_over_rpc_changes_nothing_and_holds_nobody_up(self) -> None:
        """T-150: a read-only client may ask; another one gets answers and can edit before it is finished."""
        full = self.connect()
        ids = self.make_project(full)
        third = self.result(full, "track.duplicate", {"trackIds": [ids[0]]})["tracks"][0]["id"]
        self.drain_changed(full)
        history = self.result(full, "edit.getHistory")
        read = registered(self.connect("/?access=read"))

        # Two tracks with the same notes hide each other in every bar.
        result = self.result(read, "analysis.masking", {"trackIds": [ids[0], third]})
        self.assertEqual((result["start"], result["end"]), (0, 16))
        self.assertGreaterEqual(len(result["findings"]), 1, result)
        first = result["findings"][0]
        self.assertEqual({first["hiddenTrackId"], first["maskingTrackId"]}, {ids[0], third})
        self.assertEqual(first["ranges"], [{"start": 0, "end": 16}])
        self.assertGreater(first["strength"], 0.95)
        self.assertIn("hide each other", first["description"])
        full.expect_nothing(QUIET_S)
        self.assertEqual(self.result(full, "edit.getHistory"), history)

        # An edit after the start is not in the result, and does not wait for it.
        read.send_json({"jsonrpc": "2.0", "id": 900, "method": "analysis.masking", "params": {}})
        self.result(read, "transport.get")
        self.result(full, "track.setMute", {"trackId": third, "muted": True})
        while (message := read.recv_json(timeout=60)).get("id") != 900:
            pass
        self.assertEqual(len(message["result"]["comparedTrackIds"]), 3, message)

    def test_ac3_errors_over_rpc(self) -> None:
        full = self.connect()
        ids = self.make_project(full)
        observer = registered(self.connect())
        cases = [
            ({"target": "tracks", "trackIds": [ids[0], "nope"]}, "params.trackIds[1]"),
            ({"start": 4, "end": 4}, "params.end"),
            ({"spectrogram": {"width": 4096}}, "params.spectrogram.width"),
        ]
        for params, path in cases:
            with self.subTest(params=params):
                response = full.call("analysis.analyze", params)
                self.assertIn("error", response, response)
                self.assertEqual(response["error"]["code"], INVALID_PARAMS, response)
                self.assertEqual(response["error"]["data"], {"code": "invalid_params", "path": path})
        observer.expect_nothing(QUIET_S)


def main() -> int:
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    test_rpc_server.ENGINE_EXE = sys.argv.pop(1)
    result = unittest.main(exit=False, verbosity=2).result
    return 0 if result.wasSuccessful() else 1


if __name__ == "__main__":
    sys.exit(main())
