#!/usr/bin/env python3
"""T-070 integration tests: audio and MIDI device settings commands of `vibe-engine --headless`.

AC1: selecting the test device with 48 kHz / 256 samples is reported back by audio.getDevices.
AC2: the settings (audio device choice, MIDI input enabled) persist across an engine restart with the same settings
     folder (--settings-dir).
AC3: an unsupported sample rate returns invalid_params and keeps the previous device.
Also: without --test-devices the test device can neither be selected nor kept from an earlier test-device run, and a
read-only connection cannot change devices.

Usage: test_audio_devices.py <path-to-vibe-engine> [unittest args]
"""

from __future__ import annotations

import sys
import tempfile
import time
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import test_rpc_server  # noqa: E402
from test_rpc_server import Engine  # noqa: E402
from wsclient import WebSocketClient  # noqa: E402

TEST_TYPE = "Vibe Test"
TEST_DEVICE = "Vibe Test Audio (file input)"
NULL_TYPE = "Vibe Null"
TEST_MIDI = "Vibe Test MIDI In"
SETTLE_TIMEOUT_S = 10.0


class AudioDeviceSettingsTests(unittest.TestCase):
    def setUp(self) -> None:
        self._dir = tempfile.TemporaryDirectory(prefix="vibe-t070-")
        self.addCleanup(self._dir.cleanup)
        self.home = str(Path(self._dir.name) / "home")
        Path(self.home).mkdir()
        self.settings_dir = str((Path(self._dir.name) / "settings").resolve())

    def start(self, *args: str, settings: bool = True) -> tuple[Engine, WebSocketClient]:
        extra = list(args) + (["--settings-dir", self.settings_dir] if settings else [])
        engine = Engine(extra, home=self.home)
        self.addCleanup(engine.stop)
        client = engine.connect()
        self.addCleanup(client.close)
        return engine, client

    def stop(self, engine: Engine, client: WebSocketClient) -> None:
        client.close()
        engine.stop()  # SIGTERM: clean shutdown

    def result(self, client: WebSocketClient, method: str, params: dict | None = None) -> dict:
        response = client.call(method, params if params is not None else {})
        self.assertIn("result", response, f"{method} {params} -> {response}")
        return response["result"]

    def error(self, client: WebSocketClient, method: str, params: dict) -> dict:
        response = client.call(method, params)
        self.assertIn("error", response, f"{method} {params} -> {response}")
        return response["error"]

    def find_test_midi_input(self, client: WebSocketClient) -> dict:
        """The test MIDI input from midi.listInputs once Tracktion's MIDI device list has settled."""
        deadline = time.monotonic() + SETTLE_TIMEOUT_S
        while True:
            inputs = self.result(client, "midi.listInputs")["inputs"]
            found = [i for i in inputs if i["name"] == TEST_MIDI]
            if found or time.monotonic() > deadline:
                self.assertEqual(len(found), 1, inputs)
                return found[0]
            time.sleep(0.1)

    def test_ac1_selecting_the_test_device_is_reported_by_get_devices(self) -> None:
        _, client = self.start("--test-devices")
        # Move away from the start-up default (48 kHz / 256) first, so the selection really changes the device.
        self.result(client, "audio.setDevice", {"type": NULL_TYPE, "sampleRate": 96000, "bufferSize": 1024})
        self.assertEqual(self.result(client, "audio.getDevices")["current"]["type"], NULL_TYPE)

        selected = self.result(
            client, "audio.setDevice", {"type": TEST_TYPE, "sampleRate": 48000, "bufferSize": 256}
        )
        devices = self.result(client, "audio.getDevices")
        print("T-070 AC1 audio.getDevices:", devices)
        self.assertEqual(selected, devices)

        current = devices["current"]
        self.assertEqual(current["type"], TEST_TYPE)
        self.assertEqual(current["outputDevice"], TEST_DEVICE)
        self.assertEqual(current["inputDevice"], TEST_DEVICE)
        self.assertEqual(current["sampleRate"], 48000)
        self.assertEqual(current["bufferSize"], 256)
        self.assertEqual(current["inputChannels"], ["Test In 1", "Test In 2"])
        self.assertTrue(current["isNull"])
        types = {t["name"]: t for t in devices["types"]}
        self.assertEqual(sorted(types), sorted([TEST_TYPE, NULL_TYPE]))
        self.assertEqual(types[TEST_TYPE]["inputDevices"], [TEST_DEVICE])
        self.assertIn(48000, devices["sampleRates"])
        self.assertIn(256, devices["bufferSizes"])

        # The engine's own view agrees (test.getDevices reads the open juce device directly).
        raw = self.result(client, "test.getDevices")["audioDevice"]
        self.assertEqual((raw["type"], raw["sampleRate"], raw["bufferSize"]), (TEST_TYPE, 48000, 256))
        self.assertEqual(raw["activeInputChannels"], ["Test In 1", "Test In 2"])

    def test_ac2_settings_persist_across_restart_with_the_same_settings_folder(self) -> None:
        engine, client = self.start("--test-devices")
        self.result(client, "audio.setDevice", {"sampleRate": 44100, "bufferSize": 512})
        midi = self.find_test_midi_input(client)
        self.assertTrue(midi["enabled"])
        changed = self.result(client, "midi.setInputEnabled", {"id": midi["id"], "enabled": False})
        self.assertEqual(changed, {"id": midi["id"], "name": TEST_MIDI, "enabled": False, "controller": False})
        self.stop(engine, client)

        _, client = self.start("--test-devices")
        current = self.result(client, "audio.getDevices")["current"]
        print("T-070 AC2 after restart:", current)
        self.assertEqual(current["type"], TEST_TYPE)
        self.assertEqual(current["sampleRate"], 44100)
        self.assertEqual(current["bufferSize"], 512)
        self.assertEqual(current["inputChannels"], ["Test In 1", "Test In 2"])
        self.assertFalse(self.find_test_midi_input(client)["enabled"])
        # transport.get agrees.
        self.result(client, "project.new")
        output = self.result(client, "transport.get")["audioOutput"]
        self.assertEqual((output["type"], output["sampleRate"], output["bufferSize"]), (TEST_TYPE, 44100, 512))

    def test_ac2_a_null_device_choice_persists_without_test_devices(self) -> None:
        engine, client = self.start()
        self.result(client, "audio.setDevice", {"sampleRate": 88200, "bufferSize": 128})
        self.stop(engine, client)

        _, client = self.start()
        current = self.result(client, "audio.getDevices")["current"]
        self.assertEqual((current["type"], current["sampleRate"], current["bufferSize"]), (NULL_TYPE, 88200, 128))

    def test_ac3_unsupported_sample_rate_is_invalid_params_and_keeps_the_device(self) -> None:
        _, client = self.start("--test-devices")
        self.result(client, "audio.setDevice", {"type": TEST_TYPE, "sampleRate": 48000, "bufferSize": 256})
        before = self.result(client, "audio.getDevices")
        stream_before = self.result(client, "test.getDevices")["streamSample"]

        error = self.error(client, "audio.setDevice", {"sampleRate": 12345})
        print("T-070 AC3 error:", error)
        self.assertEqual(error["data"]["code"], "invalid_params", error)
        self.assertEqual(error["data"]["path"], "params.sampleRate", error)
        self.assertEqual(error["data"]["supported"], before["sampleRates"], error)

        self.assertEqual(self.result(client, "audio.getDevices"), before)
        # Not even reopened: the device stream keeps counting from where it was (a restart would begin at 0).
        time.sleep(0.2)
        self.assertGreater(self.result(client, "test.getDevices")["streamSample"], stream_before)

        error = self.error(client, "audio.setDevice", {"type": NULL_TYPE, "sampleRate": 1000})
        self.assertEqual(error["data"]["code"], "invalid_params", error)
        self.assertEqual(self.result(client, "audio.getDevices"), before)

    def test_test_device_is_never_selectable_or_kept_without_test_devices(self) -> None:
        engine, client = self.start("--test-devices")
        self.result(client, "audio.setDevice", {"type": TEST_TYPE, "sampleRate": 96000})
        self.stop(engine, client)

        engine, client = self.start()
        devices = self.result(client, "audio.getDevices")
        self.assertEqual([t["name"] for t in devices["types"]], [NULL_TYPE])
        self.assertEqual(devices["current"]["type"], NULL_TYPE)
        self.assertEqual(devices["current"]["sampleRate"], 48000)
        error = self.error(client, "audio.setDevice", {"type": TEST_TYPE})
        self.assertEqual(error["data"]["code"], "invalid_params", error)
        self.assertEqual(error["data"]["supported"], [NULL_TYPE], error)
        self.assertEqual([i for i in self.result(client, "midi.listInputs")["inputs"] if i["name"] == TEST_MIDI], [])
        self.stop(engine, client)

        # The stored test choice was discarded, so a later test-device run starts from its default device.
        settings = (Path(self.settings_dir) / "Settings.xml").read_text(encoding="utf-8")
        self.assertNotIn("vibeAudioDevice", settings)
        _, client = self.start("--test-devices")
        current = self.result(client, "audio.getDevices")["current"]
        self.assertEqual((current["type"], current["sampleRate"]), (TEST_TYPE, 48000))

    def test_read_only_connection_cannot_change_devices(self) -> None:
        engine, _ = self.start()
        reader = engine.connect(path="/?access=read")
        self.addCleanup(reader.close)
        self.assertIn("current", self.result(reader, "audio.getDevices"))
        self.assertIn("inputs", self.result(reader, "midi.listInputs"))
        for method, params in (
            ("audio.setDevice", {"bufferSize": 512}),
            ("midi.setInputEnabled", {"id": "x", "enabled": True}),
        ):
            error = self.error(reader, method, params)
            self.assertEqual(error["data"]["code"], "permission_denied", error)


def main() -> int:
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    test_rpc_server.ENGINE_EXE = sys.argv.pop(1)
    result = unittest.main(exit=False, verbosity=2).result
    return 0 if result.wasSuccessful() else 1


if __name__ == "__main__":
    sys.exit(main())
