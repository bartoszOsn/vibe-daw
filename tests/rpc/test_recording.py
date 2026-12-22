#!/usr/bin/env python3
"""T-073/T-074 integration test: recording progress over RPC against `vibe-engine --headless --test-devices`.

AC4: during a 2 s recording, transport.recordingProgress notifications arrive at >= 10 Hz with a monotonically
increasing currentBeat, transport.get recording.active is true, and both stop within 500 ms after transport.stop
(notifications stop, recording.active is false). The finished take arrives in project.changed.

Review finding 2: a clean shutdown (SIGTERM) during a recording finishes the take as an undo step of its own, so the
final autosave copy holds it: after a restart recovery.list offers the work and recovery.restore brings the take back
(for a saved project and for a never-saved one). SIGTERM: POSIX only (Windows has no SIGTERM for console processes).
Re-review R2: the same with stdin closed (--exit-on-stdin-eof, how the MCP server ends the engine it spawned), which
is the clean shutdown path on every platform, Windows included.

T-074 AC4: a note injected on the test MIDI input appears in a transport.recordingProgress notification within 200 ms
while recording.

Usage: test_recording.py <path-to-vibe-engine> [unittest args]
"""

from __future__ import annotations

import math
import os
import struct
import sys
import tempfile
import time
import unittest
import wave
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import test_rpc_server  # noqa: E402
from test_rpc_server import Engine, registered  # noqa: E402
from wsclient import WebSocketClient  # noqa: E402

PROGRESS = "transport.recordingProgress"
TEST_MIDI = "Vibe Test MIDI In"  # vibe::audio::testMidiInputName


def settle_devices(client: WebSocketClient) -> None:
    """Waits for Tracktion's asynchronous device-list rebuild after start-up (it adds the test MIDI input), as
    RecordingRig::settleDevices does: the rebuild stops a recording in progress (restartAllTransports), so a take
    started before it would end on its own."""
    deadline = time.monotonic() + 15
    while True:
        response = client.call("midi.listInputs", {}, timeout=30)
        if any(i["name"] == TEST_MIDI for i in response["result"]["inputs"]):
            break
        if time.monotonic() > deadline:
            raise AssertionError(f"the test MIDI input never appeared: {response}")
        time.sleep(0.05)
    time.sleep(0.3)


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


class RecordingProgressTests(unittest.TestCase):
    def setUp(self) -> None:
        self._dir = tempfile.TemporaryDirectory(prefix="vibe-t073-")
        self.addCleanup(self._dir.cleanup)
        home = Path(self._dir.name) / "home"
        home.mkdir()
        wav = Path(self._dir.name) / "input.wav"
        write_wav(wav)
        self.engine = Engine(["--test-devices", "--test-audio-input", str(wav)], home=str(home))
        self.addCleanup(self.engine.stop)
        self.client: WebSocketClient = self.engine.connect()
        self.addCleanup(self.client.close)
        settle_devices(self.client)

    def result(self, method: str, params: dict | None = None) -> dict:
        response = self.client.call(method, params if params is not None else {})
        self.assertIn("result", response, f"{method} {params} -> {response}")
        return response["result"]

    def test_ac4_progress_at_10_hz_or_more_while_recording_and_none_500_ms_after_stop(self) -> None:
        self.result("project.new", {"tempoBpm": 120})
        track = self.result("track.create", {"kind": "audio"})["track"]["id"]
        self.result("track.setInput", {"trackId": track, "audioChannels": ["Test In 1", "Test In 2"]})
        self.result("track.setArmed", {"trackId": track, "armed": True})
        observer = registered(self.engine.connect())
        self.addCleanup(observer.close)

        started = self.result("transport.record")["recording"]
        self.assertTrue(started["active"])
        self.assertEqual(started["trackIds"], [track])

        window = 2.0
        start = time.monotonic()
        received: list[dict] = []
        while (remaining := start + window - time.monotonic()) > 0:
            try:
                message = observer.recv_json(timeout=remaining)
            except TimeoutError:
                break
            if message.get("method") == PROGRESS:
                received.append(message["params"])
        self.assertTrue(self.result("transport.get")["recording"]["active"])
        rate = len(received) / window
        print(f"T-073 AC4 RPC: {len(received)} {PROGRESS} notifications in {window} s = {rate:.1f} Hz")
        self.assertGreaterEqual(rate, 10)

        beats = [p["currentBeat"] for p in received]
        self.assertEqual(beats, sorted(beats), "currentBeat must not decrease")
        self.assertGreater(beats[-1], beats[0])
        for params in received:
            self.assertEqual(set(params), {"startBeat", "currentBeat", "takes"})
            self.assertEqual(params["startBeat"], started["startBeat"])
            self.assertEqual(
                params["takes"],
                [{"trackId": track, "start": params["startBeat"], "end": max(params["startBeat"], params["currentBeat"])}],
            )

        stopped = self.result("transport.stop")
        stopped_at = time.monotonic()
        self.assertFalse(stopped["recording"]["active"])
        last_progress = None
        take_seen = False
        quiet_until = stopped_at + 1.5
        while (remaining := quiet_until - time.monotonic()) > 0:
            try:
                message = observer.recv_json(timeout=remaining)
            except TimeoutError:
                break
            if message.get("method") == PROGRESS:
                last_progress = time.monotonic() - stopped_at
            if message.get("method") == "project.changed" and message["params"]["cause"] == "transport.stop":
                clips = next(t for t in message["params"]["project"]["tracks"] if t["id"] == track)["clips"]
                take_seen = len(clips) == 1
        if last_progress is not None:
            print(f"T-073 AC4 RPC: last {PROGRESS} {last_progress * 1000:.0f} ms after stop")
        self.assertTrue(last_progress is None or last_progress < 0.5, f"{PROGRESS} {last_progress} s after stop")
        self.assertFalse(self.result("transport.get")["recording"]["active"])
        self.assertTrue(take_seen, "project.changed after transport.stop carries the new clip")
        self.assertEqual(self.result("edit.getHistory")["undoDescription"], "transport.record")


class MidiRecordingProgressTests(unittest.TestCase):
    """T-074 AC4: a note injected on the test MIDI input appears in a transport.recordingProgress notification within
    200 ms while recording (and its release too); the finished clip holds it (notes.list)."""

    def setUp(self) -> None:
        self._dir = tempfile.TemporaryDirectory(prefix="vibe-t074-")
        self.addCleanup(self._dir.cleanup)
        home = Path(self._dir.name) / "home"
        home.mkdir()
        self.engine = Engine(["--test-devices"], home=str(home))
        self.addCleanup(self.engine.stop)
        self.client: WebSocketClient = self.engine.connect()
        self.addCleanup(self.client.close)
        settle_devices(self.client)

    def result(self, method: str, params: dict | None = None) -> dict:
        response = self.client.call(method, params if params is not None else {})
        self.assertIn("result", response, f"{method} {params} -> {response}")
        return response["result"]

    def wait_for_progress(self, observer: WebSocketClient, track: str, condition, timeout: float) -> dict | None:
        """The first progress notification whose MIDI take of `track` satisfies `condition` within `timeout`."""
        deadline = time.monotonic() + timeout
        while (remaining := deadline - time.monotonic()) > 0:
            try:
                message = observer.recv_json(timeout=remaining)
            except TimeoutError:
                return None
            if message.get("method") != PROGRESS:
                continue
            take = next(t for t in message["params"]["takes"] if t["trackId"] == track)
            if condition(take):
                return take
        return None

    def test_midi_ac4_an_injected_note_appears_in_recording_progress_within_200_ms(self) -> None:
        self.result("project.new", {"tempoBpm": 120})
        midi_id = self.result("test.getDevices")["testMidiInput"]["id"]
        track = self.result("track.create", {"kind": "midi"})["track"]["id"]
        self.result("track.setInput", {"trackId": track, "midiInput": midi_id})
        self.result("track.setArmed", {"trackId": track, "armed": True})
        observer = registered(self.engine.connect())
        self.addCleanup(observer.close)

        started = self.result("transport.record")["recording"]
        self.assertEqual(started["trackIds"], [track])
        first = self.wait_for_progress(observer, track, lambda take: True, 5.0)
        self.assertIsNotNone(first, "no progress notification")
        self.assertEqual(first["notes"], [])

        # Note-on due at the current block start: it is in the engine's input right away.
        injected_at = time.monotonic()
        self.result(
            "test.injectMidi", {"events": [{"sampleTime": 0, "bytes": [0x90, 64, 77]}], "relative": True}
        )
        take = self.wait_for_progress(observer, track, lambda t: any(n["pitch"] == 64 for n in t["notes"]), 1.0)
        latency = time.monotonic() - injected_at
        self.assertIsNotNone(take, "the note never appeared in transport.recordingProgress")
        print(f"T-074 AC4 RPC: the injected note appeared in {PROGRESS} after {latency * 1000:.0f} ms")
        self.assertLessEqual(latency, 0.2)
        note = take["notes"][0]
        self.assertEqual(set(note), {"pitch", "start", "length", "velocity", "held"})
        self.assertEqual((note["pitch"], note["velocity"], note["held"]), (64, 77, True))
        self.assertGreaterEqual(note["start"], 0)

        # It grows while held; the release ends it.
        self.result("test.injectMidi", {"events": [{"sampleTime": 4800, "bytes": [0x80, 64, 0]}], "relative": True})
        released = self.wait_for_progress(observer, track, lambda t: t["notes"] and not t["notes"][0]["held"], 2.0)
        self.assertIsNotNone(released, "the note-off never appeared in transport.recordingProgress")
        self.assertGreater(released["notes"][0]["length"], note["length"])

        self.result("transport.stop")
        clips = next(t for t in self.result("project.get")["tracks"] if t["id"] == track)["clips"]
        self.assertEqual(len(clips), 1)
        notes = self.result("notes.list", {"clipId": clips[0]["id"]})["notes"]
        self.assertEqual([(n["pitch"], n["velocity"]) for n in notes], [(64, 77)])
        self.assertAlmostEqual(notes[0]["start"], released["notes"][0]["start"], delta=0.004)  # 2 ms at 120 BPM
        self.assertAlmostEqual(notes[0]["length"], released["notes"][0]["length"], delta=0.004)
        self.assertEqual(self.result("edit.getHistory")["undoDescription"], "transport.record")


class ShutdownDuringRecordingTests(unittest.TestCase):
    """Review finding 2: a clean shutdown (SIGTERM, stdin EOF) during a take keeps it recoverable (ADR-094 final
    autosave)."""

    def setUp(self) -> None:
        self._dir = tempfile.TemporaryDirectory(prefix="vibe-t073-shutdown-")
        self.addCleanup(self._dir.cleanup)
        self.root = Path(self._dir.name)
        self.home = self.root / "home"
        self.home.mkdir()
        self.wav = self.root / "input.wav"
        write_wav(self.wav)

    def start(self) -> tuple[Engine, WebSocketClient]:
        args = ["--test-devices", "--test-audio-input", str(self.wav), "--exit-on-stdin-eof"]
        engine = Engine(args, home=str(self.home))
        self.addCleanup(engine.stop)
        client = engine.connect()
        self.addCleanup(client.close)
        settle_devices(client)
        return engine, client

    @staticmethod
    def call(client: WebSocketClient, method: str, params: dict | None = None) -> dict:
        response = client.call(method, params if params is not None else {}, timeout=30)
        if "result" not in response:
            raise AssertionError(f"{method} {params} -> {response}")
        return response["result"]

    def record_then_shut_down(self, save_to: Path | None, how: str) -> str:
        engine, client = self.start()
        self.call(client, "project.new", {"tempoBpm": 120})
        track = self.call(client, "track.create", {"kind": "audio", "name": "Voice"})["track"]["id"]
        self.call(client, "track.setInput", {"trackId": track, "audioChannels": ["Test In 1"]})
        self.call(client, "track.setArmed", {"trackId": track, "armed": True})
        if save_to is not None:
            self.call(client, "project.save", {"path": str(save_to)})
            self.assertFalse(self.call(client, "project.get")["dirty"])
        started = self.call(client, "transport.record")["recording"]
        self.assertTrue(started["active"])
        deadline = time.monotonic() + 15
        while True:
            recording = self.call(client, "transport.get")["recording"]
            self.assertTrue(recording["active"], "the recording ended on its own:\n" + "".join(engine.output))
            if recording["currentBeat"] >= started["startBeat"] + 3:
                break
            self.assertLess(time.monotonic(), deadline, "the recording does not advance")
            time.sleep(0.05)
        code, _ = engine.terminate() if how == "sigterm" else engine.close_stdin()
        self.assertEqual(code, 0, "".join(engine.output))
        expected = "received signal" if how == "sigterm" else "stdin closed"
        self.assertTrue(any(expected in line for line in engine.output), "".join(engine.output))
        engine.stop()
        return track

    def restore(self, track: str, project_path: str | None) -> dict:
        engine, client = self.start()
        entries = self.call(client, "recovery.list")["entries"]
        self.assertEqual(len(entries), 1, entries)
        self.assertEqual(entries[0].get("projectPath"), project_path)
        project = self.call(client, "recovery.restore", {"id": entries[0]["id"]})["project"]
        clips = next(t for t in project["tracks"] if t["id"] == track)["clips"]
        self.assertEqual(len(clips), 1, clips)
        self.assertGreaterEqual(clips[0]["length"], 2.9)
        engine.stop()
        return clips[0]

    @unittest.skipIf(os.name == "nt", "SIGTERM is TerminateProcess on Windows: no clean shutdown")
    def test_sigterm_during_recording_of_a_saved_project_keeps_the_take_recoverable(self) -> None:
        folder = self.root / "Song.vibe"
        track = self.record_then_shut_down(folder, "sigterm")
        clip = self.restore(track, str(folder))
        self.assertTrue((folder / clip["audioFile"]).is_file(), clip)

    @unittest.skipIf(os.name == "nt", "SIGTERM is TerminateProcess on Windows: no clean shutdown")
    def test_sigterm_during_recording_of_a_never_saved_project_keeps_the_take_recoverable(self) -> None:
        track = self.record_then_shut_down(None, "sigterm")
        self.restore(track, None)

    def test_stdin_eof_during_recording_of_a_saved_project_keeps_the_take_recoverable(self) -> None:
        folder = self.root / "Song.vibe"
        track = self.record_then_shut_down(folder, "stdin")
        clip = self.restore(track, str(folder))
        self.assertTrue((folder / clip["audioFile"]).is_file(), clip)

    def test_stdin_eof_during_recording_of_a_never_saved_project_keeps_the_take_recoverable(self) -> None:
        track = self.record_then_shut_down(None, "stdin")
        self.restore(track, None)


def main() -> int:
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    test_rpc_server.ENGINE_EXE = sys.argv.pop(1)
    result = unittest.main(exit=False, verbosity=2).result
    return 0 if result.wasSuccessful() else 1


if __name__ == "__main__":
    sys.exit(main())
