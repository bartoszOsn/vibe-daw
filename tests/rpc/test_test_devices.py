#!/usr/bin/env python3
"""T-069 integration tests: test audio and MIDI input devices of `vibe-engine --headless --test-devices`.

AC1: with --test-devices (and --test-audio-input WAV) the engine lists the test audio input ("Vibe Test" device with
two input channels, Tracktion audio inputs) and the virtual MIDI input "Vibe Test MIDI In" (test.getDevices), and
injected MIDI events are delivered.
AC2: without the flag neither exists, also with the settings folder of an earlier test-device run that was killed.

Usage: test_test_devices.py <path-to-vibe-engine> [unittest args]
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

TEST_TYPE = "Vibe Test"
TEST_DEVICE = "Vibe Test Audio (file input)"
TEST_MIDI = "Vibe Test MIDI In"
WAV_FRAMES = 4800
SETTLE_TIMEOUT_S = 10.0


def settings_folder(home: str) -> Path:
    """The engine's default settings folder for an engine started by test_rpc_server.Engine with this HOME (which
    also points XDG_CONFIG_HOME and APPDATA into it): <XDG_CONFIG_HOME>/VibeDAW on Linux, <APPDATA>/VibeDAW on
    Windows, <HOME>/Library/VibeDAW on macOS (vibe::userApplicationDataDirectory, T-103)."""
    if sys.platform == "win32":
        return Path(home) / "AppData" / "VibeDAW"
    if sys.platform == "darwin":
        return Path(home) / "Library" / "VibeDAW"
    return Path(home) / ".config" / "VibeDAW"


def write_wav(path: Path) -> None:
    """0.1 s of a 440 Hz sine, 48 kHz mono 16-bit."""
    with wave.open(str(path), "wb") as wav:
        wav.setnchannels(1)
        wav.setsampwidth(2)
        wav.setframerate(48000)
        frames = b"".join(
            struct.pack("<h", int(16000 * math.sin(2 * math.pi * 440 * i / 48000))) for i in range(WAV_FRAMES)
        )
        wav.writeframes(frames)


class TestDevicesTests(unittest.TestCase):
    def setUp(self) -> None:
        self._dir = tempfile.TemporaryDirectory(prefix="vibe-t069-")
        self.addCleanup(self._dir.cleanup)
        self.home = str(Path(self._dir.name) / "home")
        Path(self.home).mkdir()
        self.wav = Path(self._dir.name) / "input.wav"
        write_wav(self.wav)

    def start(self, *args: str) -> tuple[Engine, WebSocketClient]:
        engine = Engine(list(args), home=self.home)
        self.addCleanup(engine.stop)
        client = engine.connect()
        self.addCleanup(client.close)
        return engine, client

    def result(self, client: WebSocketClient, method: str, params: dict | None = None) -> dict:
        response = client.call(method, params if params is not None else {})
        self.assertIn("result", response, f"{method} {params} -> {response}")
        return response["result"]

    def settled_devices(self, client: WebSocketClient, want_midi: bool) -> dict:
        """test.getDevices once the MIDI device list has settled (Tracktion builds it asynchronously at start-up)."""
        deadline = time.monotonic() + SETTLE_TIMEOUT_S
        while True:
            devices = self.result(client, "test.getDevices")
            names = [m["name"] for m in devices["midiInputs"]]
            if (TEST_MIDI in names) == want_midi and devices["audioDevice"] is not None:
                return devices
            if time.monotonic() > deadline:
                return devices
            time.sleep(0.1)

    def assert_no_test_devices(self, client: WebSocketClient) -> None:
        devices = self.settled_devices(client, want_midi=False)
        time.sleep(0.5)  # a later MIDI rescan must not bring it back either
        devices = self.result(client, "test.getDevices")
        self.assertFalse(devices["testDevices"])
        self.assertNotIn(TEST_TYPE, [t["type"] for t in devices["audioDeviceTypes"]])
        self.assertEqual(devices["audioDevice"]["type"], "Vibe Null")
        self.assertEqual(devices["audioDevice"]["inputChannels"], [])
        self.assertEqual(devices["audioInputs"], [])
        self.assertNotIn(TEST_MIDI, [m["name"] for m in devices["midiInputs"]])
        self.assertNotIn("testAudioInput", devices)
        error = client.call("test.injectMidi", {"events": []})["error"]
        self.assertEqual(error["data"]["code"], "unknown_command", error)
        self.result(client, "project.new")
        self.assertEqual(self.result(client, "transport.get")["audioOutput"]["type"], "Vibe Null")

    def test_ac1_lists_test_audio_input_and_virtual_midi_input(self) -> None:
        _, client = self.start("--test-devices", "--test-audio-input", str(self.wav.resolve()))
        devices = self.settled_devices(client, want_midi=True)
        print("T-069 AC1 test.getDevices:", devices)

        self.assertTrue(devices["testDevices"])
        types = {t["type"]: t for t in devices["audioDeviceTypes"]}
        self.assertIn(TEST_TYPE, types)
        self.assertIn("Vibe Null", types)
        self.assertEqual(types[TEST_TYPE]["inputDevices"], [TEST_DEVICE])
        self.assertEqual(types["Vibe Null"]["inputDevices"], [])

        audio = devices["audioDevice"]
        self.assertEqual(audio["type"], TEST_TYPE)
        self.assertEqual(audio["name"], TEST_DEVICE)
        self.assertEqual(audio["inputChannels"], ["Test In 1", "Test In 2"])
        self.assertEqual(audio["activeInputChannels"], ["Test In 1", "Test In 2"])
        self.assertEqual(audio["sampleRate"], 48000)
        self.assertEqual(audio["bufferSize"], 256)
        self.assertGreater(len(devices["audioInputs"]), 0)

        self.assertEqual(devices["testAudioInput"]["lengthSamples"], WAV_FRAMES)
        self.assertEqual(devices["testAudioInput"]["fileChannels"], 1)
        self.assertEqual(Path(devices["testAudioInput"]["file"]).resolve(), self.wav.resolve())

        midi = [m for m in devices["midiInputs"] if m["name"] == TEST_MIDI]
        self.assertEqual(len(midi), 1, devices["midiInputs"])
        self.assertTrue(midi[0]["enabled"])
        self.assertEqual(midi[0]["id"], devices["testMidiInput"]["id"])

        self.assertGreaterEqual(devices["tracktionStreamOffset"], 0)

        # The test device streams in real time; injected events are delivered at their time.
        first = devices["streamSample"]
        time.sleep(0.2)
        self.assertGreater(self.result(client, "test.getDevices")["streamSample"], first)
        injected = self.result(
            client,
            "test.injectMidi",
            {
                "events": [
                    {"sampleTime": 480, "bytes": [0x90, 60, 100]},
                    {"sampleTime": 2400, "bytes": [0x80, 60, 0]},
                ],
                "relative": True,
            },
        )
        self.assertEqual(injected["queued"], 2)
        self.assertGreaterEqual(injected["referenceSample"], first)
        deadline = time.monotonic() + 5.0
        delivered = 0
        while time.monotonic() < deadline and delivered < 2:
            delivered = self.result(client, "test.getDevices")["testMidiInput"]["delivered"]
            time.sleep(0.05)
        self.assertEqual(delivered, 2)

        error = client.call("test.injectMidi", {"events": [{"sampleTime": 0, "bytes": [0x90, 60]}]})["error"]
        self.assertEqual(error["data"]["code"], "invalid_params", error)

        self.result(client, "project.new")
        output = self.result(client, "transport.get")["audioOutput"]
        self.assertEqual(output["type"], TEST_TYPE)
        self.assertTrue(output["isNull"])

    def test_ac2_without_flag_neither_device_exists(self) -> None:
        _, client = self.start()
        self.assert_no_test_devices(client)

    def test_ac2_without_flag_after_killed_test_device_run(self) -> None:
        engine, client = self.start("--test-devices")
        self.settled_devices(client, want_midi=True)
        time.sleep(2.5)  # Tracktion saves its settings file 2 s after a change
        client.close()
        engine.proc.kill()  # no clean shutdown: the settings keep the virtual MIDI input
        engine.proc.wait(timeout=15)
        engine.stop()

        # Precondition: the killed run left its virtual MIDI input (and its "Vibe Test" device setup) in the settings.
        settings_file = settings_folder(self.home) / "Settings.xml"
        self.assertTrue(settings_file.is_file(), settings_file)
        settings = settings_file.read_text(encoding="utf-8")
        self.assertIn(TEST_MIDI, settings)
        self.assertIn(f'deviceType="{TEST_TYPE}"', settings)

        _, client = self.start()
        self.assert_no_test_devices(client)

    def _run_expecting_exit(self, args: list[str]) -> str:
        with self.assertRaises(RuntimeError) as raised:
            engine = Engine(args, home=self.home)
            engine.stop()
        return str(raised.exception)

    def test_bad_test_audio_input_arguments_fail_fast(self) -> None:
        self.assertIn("needs --test-devices", self._run_expecting_exit(["--test-audio-input", str(self.wav)]))
        missing = str(Path(self._dir.name) / "missing.wav")
        output = self._run_expecting_exit(["--test-devices", "--test-audio-input", missing])
        self.assertIn("cannot read the test audio input file", output)


def main() -> int:
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    test_rpc_server.ENGINE_EXE = sys.argv.pop(1)
    result = unittest.main(exit=False, verbosity=2).result
    return 0 if result.wasSuccessful() else 1


if __name__ == "__main__":
    sys.exit(main())
