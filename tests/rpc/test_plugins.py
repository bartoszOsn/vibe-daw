#!/usr/bin/env python3
"""T-039 integration tests: plugins.scan / plugins.list over JSON-RPC against a real `vibe-engine --headless`.

AC1: scanning the test plugin folder lists VibeTestSynth as instrument and VibeTestGain as effect.
AC2: scanning a folder with VibeTestCrash completes, the engine process stays alive and keeps answering RPC, and
     the plugin is reported in `failed`.
AC3: after restarting the engine with the same --settings-dir, plugins.list still contains the scanned plugins
     without a rescan (the plugin files are deleted before the restart, so a rescan could not find them).

Review finding 1 (Linux, with the hang plugin folder): a scanner child stuck in a hanging plugin holds none of the
engine's sockets and dies with the engine, so a killed engine does not leave its RPC port bound.

Usage: test_plugins.py <vibe-engine> <test plugin folder> <crash plugin folder> [--hang-plugins <folder>]
       [unittest args]
"""

from __future__ import annotations

import os
import shutil
import signal
import socket
import sys
import tempfile
import time
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import test_rpc_server  # noqa: E402
from test_rpc_server import Engine  # noqa: E402

PLUGINS_DIR: str = ""
CRASH_PLUGINS_DIR: str = ""
HANG_PLUGINS_DIR: str = ""
SCAN_TIMEOUT_S = 120.0
NOT_FOUND = -32004
INVALID_PARAMS = -32602


def by_name(plugins: list[dict], name: str) -> dict | None:
    return next((p for p in plugins if p["name"] == name), None)


class PluginScanTests(unittest.TestCase):
    def setUp(self) -> None:
        self.tmp = tempfile.TemporaryDirectory(prefix="vibe-plugins-")
        self.addCleanup(self.tmp.cleanup)
        self.settings = os.path.join(self.tmp.name, "settings")

    def start_engine(self) -> Engine:
        engine = Engine(["--settings-dir", self.settings])
        self.addCleanup(engine.stop)
        return engine

    def result(self, client, method: str, params: dict | None = None) -> dict:  # type: ignore[no-untyped-def]
        response = client.call(method, params, timeout=SCAN_TIMEOUT_S)
        self.assertIn("result", response, response)
        return response["result"]

    def check_test_plugins(self, plugins: list[dict], folder: str) -> None:
        synth = by_name(plugins, "VibeTestSynth")
        gain = by_name(plugins, "VibeTestGain")
        self.assertIsNotNone(synth, plugins)
        self.assertIsNotNone(gain, plugins)
        assert synth is not None and gain is not None
        self.assertEqual(synth["category"], "instrument")
        self.assertEqual(gain["category"], "effect")
        for plugin, bundle in ((synth, "VibeTestSynth.vst3"), (gain, "VibeTestGain.vst3")):
            self.assertEqual(plugin["format"], "vst3")
            self.assertFalse(plugin["builtIn"])
            self.assertRegex(plugin["id"], r"^vst3:[0-9a-f]{8}$")
            self.assertEqual(os.path.normcase(plugin["path"]), os.path.normcase(os.path.join(folder, bundle)))

    def test_ac1_scan_lists_synth_as_instrument_and_gain_as_effect(self) -> None:
        engine = self.start_engine()
        client = engine.connect()
        self.addCleanup(client.close)

        scanned = self.result(client, "plugins.scan", {"paths": [PLUGINS_DIR]})
        self.assertEqual(scanned["failed"], [])
        self.assertTrue(scanned["complete"])
        self.assertEqual(scanned["remaining"], [])
        self.check_test_plugins(scanned["plugins"], PLUGINS_DIR)

        plugins = self.result(client, "plugins.list")["plugins"]
        self.assertEqual(plugins[0]["id"], "synth")
        self.assertTrue(plugins[0]["builtIn"])
        self.check_test_plugins(plugins, PLUGINS_DIR)

        # A scan without paths covers the remembered folder (and the standard VST3 folders, empty in the test HOME).
        rescanned = self.result(client, "plugins.scan")
        self.assertIn(PLUGINS_DIR, rescanned["scannedPaths"])
        self.check_test_plugins(rescanned["plugins"], PLUGINS_DIR)

    def test_ac2_crashing_plugin_is_reported_and_engine_keeps_answering(self) -> None:
        engine = self.start_engine()
        client = engine.connect()
        self.addCleanup(client.close)

        scanned = self.result(client, "plugins.scan", {"paths": [CRASH_PLUGINS_DIR, PLUGINS_DIR]})
        self.assertEqual(len(scanned["failed"]), 1, scanned)
        failure = scanned["failed"][0]
        self.assertEqual(
            os.path.normcase(failure["path"]), os.path.normcase(os.path.join(CRASH_PLUGINS_DIR, "VibeTestCrash.vst3"))
        )
        self.assertIn("crashed", failure["reason"])
        self.check_test_plugins(scanned["plugins"], PLUGINS_DIR)

        # The engine process is alive and answers on the same and on a new connection.
        self.assertIsNone(engine.proc.poll())
        self.assertIsNone(by_name(self.result(client, "plugins.list")["plugins"], "VibeTestCrash"))
        self.result(client, "track.create", {"kind": "midi"})
        other = engine.connect()
        self.addCleanup(other.close)
        self.assertEqual(len(self.result(other, "track.list")["tracks"]), 1)

    def test_ac3_catalogue_survives_restart_without_rescan(self) -> None:
        installed = os.path.join(self.tmp.name, "vst3")
        for bundle in ("VibeTestSynth.vst3", "VibeTestGain.vst3"):
            shutil.copytree(os.path.join(PLUGINS_DIR, bundle), os.path.join(installed, bundle))

        first = self.start_engine()
        client = first.connect()
        self.result(client, "plugins.scan", {"paths": [installed]})
        listed = self.result(client, "plugins.list")["plugins"]
        self.check_test_plugins(listed, installed)
        client.close()
        first.stop()

        # Without the plugin files, the restarted engine can only list them from its settings.
        shutil.rmtree(installed)
        second = self.start_engine()
        client = second.connect()
        self.addCleanup(client.close)
        self.assertEqual(self.result(client, "plugins.list")["plugins"], listed)

    def test_scan_errors(self) -> None:
        engine = self.start_engine()
        client = engine.connect()
        self.addCleanup(client.close)

        error = client.call("plugins.scan", {"paths": ["relative/vst3"]})["error"]
        self.assertEqual(error["code"], INVALID_PARAMS)
        self.assertEqual(error["data"], {"code": "invalid_params", "path": "params.paths[0]"})

        missing = os.path.join(self.tmp.name, "missing")
        error = client.call("plugins.scan", {"paths": [missing]})["error"]
        self.assertEqual(error["code"], NOT_FOUND)
        self.assertEqual(error["data"]["code"], "not_found")

        self.assertEqual([p["id"] for p in self.result(client, "plugins.list")["plugins"]], BUILTIN_IDS)


# The built-in devices in plugins.list order: the synth (T-017), the sampler (T-045), then the built-in effects (T-046).
BUILTIN_IDS = ["synth", "sampler", "drumSynth", "eq", "compressor", "reverb", "delay", "chorus", "filter"]


def worker_pids(parent: int) -> list[int]:
    """Scanner children of `parent` (after their exec: the command line has the worker flag)."""
    pids = []
    for entry in os.listdir("/proc"):
        if not entry.isdigit():
            continue
        try:
            with open(f"/proc/{entry}/stat") as f:
                ppid = int(f.read().rsplit(")", 1)[1].split()[1])
            with open(f"/proc/{entry}/cmdline", "rb") as f:
                cmdline = f.read()
        except (OSError, ValueError, IndexError):
            continue
        if ppid == parent and b"--plugin-scan-worker" in cmdline:
            pids.append(int(entry))
    return pids


def sockets_of(pid: int, min_fd: int = 0) -> set[str]:
    """The sockets (socket:[inode]) open in process `pid` at descriptors >= min_fd."""
    sockets = set()
    for fd in os.listdir(f"/proc/{pid}/fd"):
        try:
            target = os.readlink(f"/proc/{pid}/fd/{fd}")
        except OSError:
            continue
        if int(fd) >= min_fd and target.startswith("socket:"):
            sockets.add(target)
    return sockets


def is_running(pid: int) -> bool:
    """False if the process is gone or a zombie."""
    try:
        with open(f"/proc/{pid}/stat") as f:
            return f.read().rsplit(")", 1)[1].split()[0] != "Z"
    except OSError:
        return False


class OrphanedWorkerTests(unittest.TestCase):
    def test_review1_hung_worker_does_not_keep_the_rpc_port_after_the_engine_dies(self) -> None:
        if not HANG_PLUGINS_DIR:
            self.skipTest("Linux only: needs --hang-plugins (the VibeTestHang bundle is built on Linux)")
        tmp = tempfile.TemporaryDirectory(prefix="vibe-plugins-")
        self.addCleanup(tmp.cleanup)
        engine = Engine(["--settings-dir", os.path.join(tmp.name, "settings")])
        self.addCleanup(engine.stop)
        client = engine.connect()
        self.addCleanup(client.close)

        # The scan hangs in the worker (the plugin's library never finishes loading); do not wait for the answer.
        client.send_json({"jsonrpc": "2.0", "id": 1, "method": "plugins.scan", "params": {"paths": [HANG_PLUGINS_DIR]}})
        deadline = time.monotonic() + 20
        workers: list[int] = []
        while not workers and time.monotonic() < deadline:
            workers = worker_pids(engine.proc.pid)
            time.sleep(0.05)
        self.assertEqual(len(workers), 1, "no scanner child appeared")
        worker = workers[0]

        def kill_worker() -> None:
            try:
                os.kill(worker, signal.SIGKILL)
            except OSError:
                pass

        self.addCleanup(kill_worker)
        time.sleep(1.0)  # well into the hanging load
        self.assertTrue(is_running(worker))
        # None of the engine's own sockets (RPC listener, client connections) may be open in the child. Standard
        # streams are the test's, and the child's own sockets (JUCE's message queue) are not the engine's.
        engine_sockets = sockets_of(engine.proc.pid, min_fd=3)
        self.assertTrue(engine_sockets, "the engine should have sockets open")
        self.assertEqual(engine_sockets & sockets_of(worker), set(), "the scanner child holds engine sockets")

        port = engine.port
        engine.proc.kill()
        engine.proc.wait(timeout=10)

        deadline = time.monotonic() + 10
        while is_running(worker) and time.monotonic() < deadline:
            time.sleep(0.05)
        self.assertFalse(is_running(worker), "the scanner child outlived the engine")

        # Nobody listens on the engine's port any more: a new server can take it.
        with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as server:
            server.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
            server.bind(("127.0.0.1", port))
            server.listen()


def main() -> int:
    global PLUGINS_DIR, CRASH_PLUGINS_DIR, HANG_PLUGINS_DIR
    if len(sys.argv) < 4:
        print(__doc__)
        return 2
    test_rpc_server.ENGINE_EXE = sys.argv.pop(1)
    PLUGINS_DIR = os.path.abspath(sys.argv.pop(1))
    CRASH_PLUGINS_DIR = os.path.abspath(sys.argv.pop(1))
    if len(sys.argv) > 2 and sys.argv[1] == "--hang-plugins":
        HANG_PLUGINS_DIR = os.path.abspath(sys.argv[2])
        del sys.argv[1:3]
    result = unittest.main(exit=False, verbosity=2).result
    return 0 if result.wasSuccessful() else 1


if __name__ == "__main__":
    sys.exit(main())
