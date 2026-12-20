#!/usr/bin/env python3
"""T-043: hosting check for a third-party VST3 instrument against a real `vibe-engine --headless`.

Scenario (all through JSON-RPC, i.e. the command layer, as an AI agent would do it):
  1. start `vibe-engine --headless --port 0 --exit-on-stdin-eof` with its own HOME/settings/temp folders,
  2. `plugins.scan` the plugin folder (repeated with `remaining` until the scan is complete),
  3. find the instrument by name in the scan result (category "instrument", format "vst3"),
  4. `track.create` a MIDI track, `device.addInstrument` the plugin, `clip.createMidi` + `notes.add` one note,
  5. `project.render` the song to a WAV and require a peak above --min-peak-db (default -40 dBFS), checked both
     in the command result and in the samples of the written file,
  6. close stdin (the engine's clean shutdown path on every platform) and require exit code 0.

The CI workflow .github/workflows/oss-plugin.yml runs it with Surge XT (downloaded, pinned by SHA-256); the
ctest "T-043 OSS plugin scenario script with VibeTestSynth" runs it with the repository's own test synth so the
script keeps working between the weekly runs.

Usage: oss_plugin_check.py --engine <vibe-engine> --plugin-dir <folder> --plugin-name <name> [--min-peak-db -40]
Exit code 0 = pass, 1 = fail, 2 = usage error.
"""

from __future__ import annotations

import argparse
import math
import os
import queue
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

from test_render import read_float_wav  # noqa: E402
from wsclient import WebSocketClient  # noqa: E402

STARTUP_TIMEOUT_S = 60.0
CALL_TIMEOUT_S = 120.0  # a debug engine loading a large plugin can be slow
MAX_SCAN_ROUNDS = 10  # plugins.scan returns `remaining` when its 40 s budget is used up (ADR-060)
EXIT_TIMEOUT_S = 60.0


class CheckFailed(Exception):
    pass


class HeadlessEngine:
    """`vibe-engine --headless --port 0 --exit-on-stdin-eof`; closing stdin is the clean shutdown request."""

    def __init__(self, exe: str, home: str) -> None:
        env = dict(os.environ)
        env["HOME"] = home
        env["XDG_CONFIG_HOME"] = os.path.join(home, ".config")
        env["APPDATA"] = os.path.join(home, "AppData")
        for name in ("TMPDIR", "TMP", "TEMP"):
            env[name] = home
        env.pop("DISPLAY", None)
        env.pop("WAYLAND_DISPLAY", None)
        settings = os.path.join(home, "settings")
        self.proc = subprocess.Popen(
            [exe, "--headless", "--port", "0", "--exit-on-stdin-eof", "--settings-dir", settings],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            env=env,
            text=True,
            encoding="utf-8",
            errors="replace",
        )
        self.output: list[str] = []
        lines: queue.Queue[str | None] = queue.Queue()

        def pump() -> None:
            assert self.proc.stdout is not None
            for line in self.proc.stdout:
                self.output.append(line)
                lines.put(line)
            lines.put(None)

        self._pump = threading.Thread(target=pump, daemon=True)
        self._pump.start()

        self.port = 0
        deadline = time.monotonic() + STARTUP_TIMEOUT_S
        while not self.port:
            try:
                line = lines.get(timeout=max(0.1, deadline - time.monotonic()))
            except queue.Empty:
                raise CheckFailed("engine did not print VIBE_RPC_PORT in time") from None
            if line is None:
                raise CheckFailed(f"engine exited before listening (code {self.proc.wait()})")
            if line.startswith("VIBE_RPC_PORT="):
                self.port = int(line.strip().split("=", 1)[1])

    def shutdown(self) -> int | None:
        """Closes stdin and waits; returns the exit code, or None if the engine did not exit in time."""
        assert self.proc.stdin is not None
        try:
            self.proc.stdin.close()
        except OSError:
            pass
        try:
            return self.proc.wait(timeout=EXIT_TIMEOUT_S)
        except subprocess.TimeoutExpired:
            return None
        finally:
            self._pump.join(timeout=10)

    def kill(self) -> None:
        if self.proc.poll() is None:
            self.proc.kill()
            self.proc.wait(timeout=30)
        self._pump.join(timeout=10)


def result(client: WebSocketClient, method: str, params: dict | None = None) -> dict:
    response = client.call(method, params if params is not None else {}, timeout=CALL_TIMEOUT_S)
    if "result" not in response:
        raise CheckFailed(f"{method} {params} failed: {response.get('error', response)}")
    return response["result"]


def scan(client: WebSocketClient, folder: str) -> list[dict]:
    """Scans `folder` until the scan is complete; returns every plugin found and fails on crashed plugins."""
    plugins: list[dict] = []
    failed: list[dict] = []
    paths = [folder]
    for _ in range(MAX_SCAN_ROUNDS):
        scanned = result(client, "plugins.scan", {"paths": paths})
        plugins.extend(scanned["plugins"])
        failed.extend(scanned["failed"])
        print(
            f"plugins.scan: {len(scanned['plugins'])} plugin(s), {len(scanned['failed'])} failed, "
            f"complete={scanned['complete']}"
        )
        if scanned["complete"]:
            break
        paths = scanned["remaining"]
    else:
        raise CheckFailed(f"plugins.scan still incomplete after {MAX_SCAN_ROUNDS} calls")
    for failure in failed:
        print(f"  scan failure: {failure}")
    return plugins


def run_scenario(client: WebSocketClient, plugin_dir: str, plugin_name: str, min_peak_db: float, out: Path) -> None:
    plugins = scan(client, plugin_dir)
    for plugin in plugins:
        print(f"  found {plugin['id']} {plugin['name']!r} ({plugin['category']}) {plugin.get('path', '')}")
    matches = [p for p in plugins if p["name"] == plugin_name and p["format"] == "vst3"]
    if len(matches) != 1:
        raise CheckFailed(f"expected exactly one VST3 plugin named {plugin_name!r} in {plugin_dir}, got {matches}")
    plugin = matches[0]
    if plugin["category"] != "instrument":
        raise CheckFailed(f"{plugin_name} is scanned as {plugin['category']!r}, expected 'instrument'")

    track = result(client, "track.create", {"kind": "midi", "name": plugin_name})["track"]["id"]
    device = result(client, "device.addInstrument", {"trackId": track, "pluginId": plugin["id"]})["device"]
    print(f"device.addInstrument: {device}")
    if device["pluginId"] != plugin["id"]:
        raise CheckFailed(f"device.addInstrument added {device}, expected plugin {plugin['id']}")
    clip = result(client, "clip.createMidi", {"trackId": track, "start": 0, "length": 4})["clip"]["id"]
    result(client, "notes.add", {"clipId": clip, "notes": [{"pitch": 60, "start": 0, "length": 1, "velocity": 100}]})

    rendered = result(client, "project.render", {"path": str(out)})
    print(f"project.render: {rendered}")
    channels, rate, samples = read_float_wav(out)
    peak = max((abs(s) for s in samples if math.isfinite(s)), default=0.0)
    file_peak_db = 20 * math.log10(peak) if peak > 0 else -200.0
    print(f"rendered file: {channels} ch, {rate} Hz, {len(samples) // max(1, channels)} frames, peak {file_peak_db:.1f} dBFS")
    if not all(math.isfinite(s) for s in samples):
        raise CheckFailed("the render contains NaN or Inf samples")
    if rendered["peakDb"] <= min_peak_db or file_peak_db <= min_peak_db:
        raise CheckFailed(
            f"render too quiet: peakDb {rendered['peakDb']:.1f} / file {file_peak_db:.1f} dBFS, "
            f"expected > {min_peak_db} dBFS"
        )


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--engine", required=True, help="path of vibe-engine")
    parser.add_argument("--plugin-dir", required=True, help="absolute folder to scan for the VST3 plugin")
    parser.add_argument("--plugin-name", required=True, help="plugin name as reported by plugins.list")
    parser.add_argument("--min-peak-db", type=float, default=-40.0, help="the render peak must be above this")
    args = parser.parse_args()
    plugin_dir = os.path.abspath(args.plugin_dir)
    if not os.path.isdir(plugin_dir):
        print(f"FAIL: plugin folder not found: {plugin_dir}")
        return 2

    with tempfile.TemporaryDirectory(prefix="vibe-oss-plugin-") as home:
        engine: HeadlessEngine | None = None
        try:
            engine = HeadlessEngine(os.path.abspath(args.engine), home)
            client = WebSocketClient("127.0.0.1", engine.port, timeout=CALL_TIMEOUT_S)
            try:
                run_scenario(client, plugin_dir, args.plugin_name, args.min_peak_db, Path(home) / "one-note.wav")
            finally:
                client.close()
            code = engine.shutdown()
            if code != 0:
                raise CheckFailed(f"engine exit code {code} after stdin EOF, expected 0")
            if not any("stdin closed" in line for line in engine.output):
                raise CheckFailed("engine exited without its clean shutdown message")
        except Exception as error:  # noqa: BLE001 - every failure is reported with the engine log
            if engine is not None:
                engine.kill()
                print("---- engine output ----")
                print("".join(engine.output), end="")
                print("-----------------------")
            print(f"FAIL: {error}")
            return 1
        print("".join(engine.output[-5:]), end="")
        print(f"OK: {args.plugin_name} scanned, played one note above {args.min_peak_db} dBFS, engine exited with 0")
        return 0


if __name__ == "__main__":
    sys.exit(main())
