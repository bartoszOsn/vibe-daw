#!/usr/bin/env python3
"""T-024 integration tests: read-only RPC connections against a real `vibe-engine --headless --port 0`.

Iterates the command schema (schema/commands/*.json): on a connection opened with `?access=read` every
`mutates: true` command is refused with `permission_denied` (-32012) and the project stays unchanged, while
every query succeeds and project.changed notifications still arrive.

Usage: test_permissions.py <path-to-vibe-engine> [unittest args]
"""

from __future__ import annotations

import json
import struct
import sys
import tempfile
import unittest
import wave
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import test_rpc_server  # noqa: E402
from test_rpc_server import Engine, registered  # noqa: E402
from wsclient import ConnectionClosed, WebSocketClient  # noqa: E402

SCHEMA_COMMANDS = Path(__file__).resolve().parents[2] / "schema" / "commands"
PERMISSION_DENIED = -32012
QUIET_S = 0.5


def schema_commands() -> list[dict]:
    commands = [json.loads(path.read_text(encoding="utf-8")) for path in sorted(SCHEMA_COMMANDS.glob("*.json"))]
    if not commands:
        raise AssertionError(f"no commands found in {SCHEMA_COMMANDS}")
    return commands


class PermissionTests(unittest.TestCase):
    engine: Engine

    @classmethod
    def setUpClass(cls) -> None:
        cls.engine = Engine()

    @classmethod
    def tearDownClass(cls) -> None:
        cls.engine.stop()

    def connect(self, path: str = "/") -> WebSocketClient:
        client = WebSocketClient("127.0.0.1", self.engine.port, path=path)
        self.addCleanup(client.close)
        return client

    def result(self, client: WebSocketClient, method: str, params: dict | None = None) -> dict:
        response = client.call(method, params if params is not None else {})
        self.assertIn("result", response, f"{method} {params} -> {response}")
        return response["result"]

    def drain_changed(self, client: WebSocketClient) -> None:
        """Waits for the project.changed broadcast that follows a successful mutating command."""
        message = client.recv_json()
        self.assertEqual(message.get("method"), "project.changed", message)

    def write_wav(self, folder_name: str | None = None) -> str:
        """0.5 s of a 48 kHz mono 16-bit square wave (standard library only); removed after the test."""
        if folder_name is None:
            folder = tempfile.TemporaryDirectory()
            self.addCleanup(folder.cleanup)
            folder_name = folder.name
        path = Path(folder_name) / "square.wav"
        with wave.open(str(path), "wb") as out:
            out.setnchannels(1)
            out.setsampwidth(2)
            out.setframerate(48000)
            out.writeframes(b"".join(struct.pack("<h", 16000 if (i // 24) % 2 == 0 else -16000) for i in range(24000)))
        return str(path)

    def make_project(self, full: WebSocketClient) -> dict:
        """A project with a MIDI track, a clip and a note, and an audio clip (T-023); returns ids for query params."""
        self.result(full, "project.new")
        self.drain_changed(full)
        track = self.result(full, "track.create", {"kind": "midi", "name": "Lead"})
        self.drain_changed(full)
        clip = self.result(full, "clip.createMidi", {"trackId": track["track"]["id"], "start": 0, "length": 4})
        self.drain_changed(full)
        self.result(full, "notes.add", {"clipId": clip["clip"]["id"], "notes": [{"pitch": 60, "start": 0, "length": 1}]})
        self.drain_changed(full)
        audio = self.result(full, "track.create", {"kind": "audio"})
        self.drain_changed(full)
        audio_clip = self.result(
            full, "clip.importAudio", {"trackId": audio["track"]["id"], "filePath": self.write_wav(), "start": 0}
        )
        self.drain_changed(full)
        device = self.result(full, "device.addInstrument", {"trackId": track["track"]["id"]})  # T-041
        self.drain_changed(full)
        sampler_track = self.result(full, "track.create", {"kind": "midi"})  # T-045
        self.drain_changed(full)
        sampler = self.result(full, "device.addInstrument", {"trackId": sampler_track["track"]["id"], "pluginId": "sampler"})
        self.drain_changed(full)
        sound = self.result(  # T-147
            full, "sampler.addSound", {"deviceId": sampler["device"]["id"], "sound": {"filePath": self.write_wav()}}
        )
        self.drain_changed(full)
        drum_track = self.result(full, "track.create", {"kind": "midi"})  # T-144
        self.drain_changed(full)
        drum_synth = self.result(
            full, "device.addInstrument", {"trackId": drum_track["track"]["id"], "pluginId": "drumSynth"}
        )
        self.drain_changed(full)
        # T-079: version.list needs a saved project.
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.result(full, "project.save", {"path": str(Path(folder.name) / "permissions.vibe")})
        self.drain_changed(full)
        self.result(full, "samples.addFolder", {"path": folder.name})  # T-148
        self.drain_changed(full)
        return {
            "trackId": track["track"]["id"],
            "clipId": clip["clip"]["id"],
            "audioClipId": audio_clip["clip"]["id"],
            "deviceId": device["device"]["id"],
            "samplerId": sampler["device"]["id"],
            "soundId": sound["sound"]["id"],
            "drumSynthId": drum_synth["device"]["id"],
            "sampleFolder": folder.name,
            "sampleFile": self.write_wav(folder.name),
        }

    def query_params(self, method: str, ids: dict) -> dict:
        if method == "notes.list":
            return {"clipId": ids["clipId"]}
        if method == "clip.getPeaks":
            return {"clipId": ids["audioClipId"], "pointsPerBeat": 4}
        if method in ("device.listParameters", "device.listPresets", "device.openEditor", "device.closeEditor"):
            return {"deviceId": ids["deviceId"]}
        if method in ("live.watch", "live.unwatch", "live.getData"):  # T-127: only reads
            return {"deviceId": ids["deviceId"]}
        if method == "device.getParameter":
            return {"deviceId": ids["deviceId"], "parameterId": "level"}
        if method in ("track.noteOn", "track.noteOff", "track.playNote"):  # T-125: sound only, no change
            return {"trackId": ids["trackId"], "pitch": 60}
        if method == "sampler.getSounds":
            return {"deviceId": ids["samplerId"]}
        if method == "sampler.getPeaks":  # T-147
            return {"deviceId": ids["samplerId"], "soundId": ids["soundId"]}
        if method == "drumSynth.getWaveform":  # T-144
            return {"deviceId": ids["drumSynthId"], "drum": "kick"}
        if method == "analysis.audition":
            return {"pluginId": "synth"}
        if method == "analysis.detectTempo":  # T-133
            return {"clipId": ids["audioClipId"]}
        if method in ("samples.startPreview", "samples.getPeaks", "analysis.analyzeFile"):  # T-149
            return {"filePath": ids["sampleFile"]}
        if method == "samples.setPreviewVolume":
            return {"volumeDb": -6}
        if method == "automation.listTargets":  # T-077
            return {"trackId": ids["trackId"]}
        if method == "automation.get":
            return {"trackId": ids["trackId"], "target": "volume"}
        if method == "version.diff":  # T-081: needs no saved version
            return {"from": "current", "to": "current"}
        if method == "samples.listSubfolders":  # T-148
            return {"path": ids["sampleFolder"]}
        return {}

    def test_ac1_read_connection_refuses_every_mutating_command(self) -> None:
        full = self.connect()
        ids = self.make_project(full)
        before = self.result(full, "project.get")

        read = registered(self.connect("/?access=read"))
        mutating = [c["name"] for c in schema_commands() if c["mutates"]]
        self.assertIn("track.create", mutating)
        self.assertIn("project.save", mutating)
        self.assertIn("transport.play", mutating)

        for method in mutating:
            # Empty params and plausible params that would succeed on a full connection.
            for params in ({}, {"kind": "midi"}, {"trackId": ids["trackId"]}, {"clipId": ids["clipId"]}):
                with self.subTest(method=method, params=params):
                    response = read.call(method, params)
                    self.assertNotIn("result", response, response)
                    error = response["error"]
                    self.assertEqual(error["code"], PERMISSION_DENIED, response)
                    self.assertEqual(error["data"]["code"], "permission_denied", response)
                    self.assertEqual(error["data"]["method"], method, response)
            # The same command as a JSON-RPC notification (no id, no response) must not run either.
            read.send_json({"jsonrpc": "2.0", "method": method, "params": {"kind": "midi"}})

        self.assertEqual(self.result(read, "project.get"), before)
        self.assertEqual(self.result(full, "project.get"), before)
        # Nothing changed, so no project.changed was broadcast to anyone.
        read.expect_nothing(QUIET_S)
        full.expect_nothing(QUIET_S)

    def test_ac1_read_connection_runs_every_query(self) -> None:
        full = self.connect()
        ids = self.make_project(full)
        read = self.connect("/?access=read")

        queries = [c["name"] for c in schema_commands() if not c["mutates"]]
        for method in (
            "project.get",
            "track.list",
            "transport.get",
            "notes.list",
            "clip.getPeaks",
            "edit.getHistory",
            "analysis.analyze",  # T-063: the "ears" are a query (master, whole song with the default params)
            "analysis.audition",  # T-065: a plugin alone in a temporary edit
            "version.list",  # T-079
            "version.diff",  # T-081
        ):
            self.assertIn(method, queries)
        for method in queries:
            with self.subTest(method=method):
                response = read.call(method, self.query_params(method, ids))
                if method in ("device.openEditor", "device.closeEditor"):
                    # T-044: allowed on read connections, but the headless engine shows no windows.
                    self.assertEqual(response["error"]["data"]["code"], "not_supported", response)
                    continue
                self.assertIn("result", response, response)

    def test_read_connection_still_receives_project_changed(self) -> None:
        full = self.connect()
        ids = self.make_project(full)
        read = registered(self.connect("/?access=read"))

        self.result(full, "track.rename", {"trackId": ids["trackId"], "name": "Bass"})
        self.drain_changed(full)
        message = read.recv_json()
        self.assertEqual(message.get("method"), "project.changed", message)
        self.assertEqual(message["params"]["cause"], "track.rename")
        self.assertEqual(message["params"]["project"]["tracks"][0]["name"], "Bass")

    def test_ac3_default_and_explicit_full_access_can_mutate(self) -> None:
        for path in ("/", "/?access=full"):
            with self.subTest(path=path):
                client = self.connect(path)
                self.result(client, "project.new")
                self.drain_changed(client)
                self.result(client, "track.create", {"kind": "audio"})
                self.drain_changed(client)

    def test_invalid_access_level_is_refused(self) -> None:
        for path in ("/?access=READ", "/?access=", "/?access=write", "/?access=read&access=full", "/?acess=read"):
            with self.subTest(path=path):
                client = self.connect(path)
                client.send_json({"jsonrpc": "2.0", "id": 1, "method": "project.get"})
                with self.assertRaises(ConnectionClosed) as ctx:
                    client.recv_json(timeout=5)
                self.assertEqual(ctx.exception.code, 1008)


def main() -> int:
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    test_rpc_server.ENGINE_EXE = sys.argv.pop(1)
    result = unittest.main(exit=False, verbosity=2).result
    return 0 if result.wasSuccessful() else 1


if __name__ == "__main__":
    sys.exit(main())
