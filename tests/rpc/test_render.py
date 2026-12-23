#!/usr/bin/env python3
"""T-089 AC1 integration test: `project.render` over JSON-RPC against a real `vibe-engine --headless --port 0`
writes a WAV identical (within 1e-6 per sample) to `vibe::renderToWav` of the same Edit.

Method: the test builds a one-note synth project over RPC, saves it (project.save) and renders it (project.render).
The reference is rendered by `vibe-render-reference` (tests/tools/RenderReference.cpp), which opens the saved
project and calls vibe::renderToWav (Edit overload) directly, outside the command layer and the RPC server.

Usage: test_render.py <path-to-vibe-engine> <path-to-vibe-render-reference> [unittest args]
"""

from __future__ import annotations

import os
import struct
import subprocess
import sys
import tempfile
import unittest
from array import array
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import test_rpc_server  # noqa: E402
from test_rpc_server import Engine  # noqa: E402

REFERENCE_EXE: str = ""
TOLERANCE = 1e-6
WAVE_FORMAT_IEEE_FLOAT = 3
WAVE_FORMAT_EXTENSIBLE = 0xFFFE


def read_float_wav(path: Path) -> tuple[int, int, array]:
    """Returns (channels, sample rate, interleaved float32 samples) of a 32-bit float WAV (plain or extensible)."""
    data = path.read_bytes()
    if data[0:4] != b"RIFF" or data[8:12] != b"WAVE":
        raise ValueError(f"{path}: not a RIFF/WAVE file")
    pos = 12
    fmt: tuple[int, int, int, int] | None = None
    samples: array | None = None
    while pos + 8 <= len(data):
        chunk_id = data[pos : pos + 4]
        size = struct.unpack_from("<I", data, pos + 4)[0]
        body = data[pos + 8 : pos + 8 + size]
        if chunk_id == b"fmt ":
            tag, channels, rate = struct.unpack_from("<HHI", body, 0)
            bits = struct.unpack_from("<H", body, 14)[0]
            if tag == WAVE_FORMAT_EXTENSIBLE:
                tag = struct.unpack_from("<H", body, 24)[0]  # first two bytes of the sub-format GUID
            fmt = (tag, channels, rate, bits)
        elif chunk_id == b"data":
            samples = array("f")
            samples.frombytes(body[: len(body) - len(body) % 4])
            if sys.byteorder != "little":
                samples.byteswap()
        pos += 8 + size + (size & 1)
    if fmt is None or samples is None:
        raise ValueError(f"{path}: missing fmt or data chunk")
    tag, channels, rate, bits = fmt
    if tag != WAVE_FORMAT_IEEE_FLOAT or bits != 32:
        raise ValueError(f"{path}: expected 32-bit IEEE float, got format {tag} with {bits} bits")
    return channels, rate, samples


class RenderTests(unittest.TestCase):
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
        self.tmp = tempfile.TemporaryDirectory(prefix="vibe-render-")
        self.addCleanup(self.tmp.cleanup)

    def result(self, method: str, params: dict | None = None) -> dict:
        response = self.client.call(method, params if params is not None else {})
        self.assertIn("result", response, f"{method} {params} -> {response}")
        return response["result"]

    def build_one_note_synth_project(self) -> None:
        self.result("project.new")
        track = self.result("track.create", {"kind": "midi", "name": "Synth"})["track"]["id"]
        self.result("device.addInstrument", {"trackId": track})
        clip = self.result("clip.createMidi", {"trackId": track, "start": 0, "length": 4})["clip"]["id"]
        self.result("notes.add", {"clipId": clip, "notes": [{"pitch": 60, "start": 0, "length": 1, "velocity": 100}]})

    def render_reference(self, project: Path, out: Path, start: float, end: float, rate: int) -> None:
        completed = subprocess.run(
            [REFERENCE_EXE, str(project), str(out), repr(start), repr(end), str(rate)],
            capture_output=True,
            text=True,
            timeout=90,
            env={**os.environ, "HOME": self.tmp.name, "TMPDIR": self.tmp.name},
        )
        self.assertEqual(completed.returncode, 0, completed.stdout + completed.stderr)

    def assert_same_audio(self, rendered: Path, reference: Path) -> None:
        channels, rate, samples = read_float_wav(rendered)
        ref_channels, ref_rate, ref_samples = read_float_wav(reference)
        self.assertEqual((channels, rate), (ref_channels, ref_rate))
        self.assertEqual(channels, 2)
        self.assertEqual(len(samples), len(ref_samples))
        max_diff = max((abs(a - b) for a, b in zip(samples, ref_samples)), default=0.0)
        peak = max((abs(a) for a in samples), default=0.0)
        print(f"T-089 AC1: {len(samples) // channels} frames, peak {peak:.4f}, max |diff| {max_diff:.3g}")
        self.assertGreater(peak, 0.01, "the note must be audible")
        self.assertLessEqual(max_diff, TOLERANCE)

    def test_ac1_render_over_rpc_matches_render_to_wav(self) -> None:
        self.build_one_note_synth_project()
        project = Path(self.tmp.name) / "one-note.vibe"
        self.result("project.save", {"path": str(project)})
        before = self.result("project.get")

        # Default range: the song (0 .. end of the clip = 4 beats = 2 s at 120 BPM).
        rendered = Path(self.tmp.name) / "rpc.wav"
        result = self.result("project.render", {"path": str(rendered)})
        self.assertEqual(result["path"], str(rendered))
        self.assertEqual(result["sampleRate"], 48000)
        self.assertEqual(result["lengthSamples"], 96000)
        self.assertGreater(result["peakDb"], -40)

        reference = Path(self.tmp.name) / "reference.wav"
        self.render_reference(project, reference, 0.0, 4.0, 48000)
        self.assert_same_audio(rendered, reference)

        # A custom range at 44.1 kHz matches too.
        rendered44 = Path(self.tmp.name) / "rpc44.wav"
        result44 = self.result("project.render", {"path": str(rendered44), "start": 0.5, "end": 3, "sampleRate": 44100})
        self.assertEqual(result44["lengthSamples"], round(1.25 * 44100))
        reference44 = Path(self.tmp.name) / "reference44.wav"
        self.render_reference(project, reference44, 0.5, 3.0, 44100)
        self.assert_same_audio(rendered44, reference44)

        # AC4 over RPC: the project is unchanged.
        self.assertEqual(self.result("project.get"), before)

    def test_ac3_errors_over_rpc(self) -> None:
        self.build_one_note_synth_project()
        error = self.client.call("project.render", {"path": "mix.wav"})["error"]
        self.assertEqual(error["code"], -32602)
        self.assertEqual(error["data"], {"code": "invalid_params", "path": "params.path"})

        missing = Path(self.tmp.name) / "missing"
        error = self.client.call("project.render", {"path": str(missing / "mix.wav")})["error"]
        self.assertEqual(error["data"]["code"], "io_error")
        self.assertEqual(error["data"]["path"], str(missing))
        self.assertFalse(missing.exists())
        self.assertEqual(os.listdir(self.tmp.name), [])


def main() -> int:
    global REFERENCE_EXE
    if len(sys.argv) < 3:
        print(__doc__)
        return 2
    test_rpc_server.ENGINE_EXE = sys.argv.pop(1)
    REFERENCE_EXE = sys.argv.pop(1)
    result = unittest.main(exit=False, verbosity=2).result
    return 0 if result.wasSuccessful() else 1


if __name__ == "__main__":
    sys.exit(main())
