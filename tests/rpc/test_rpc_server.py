#!/usr/bin/env python3
"""T-007 integration tests: JSON-RPC 2.0 over WebSocket against a real `vibe-engine --headless --port 0`.

Usage: test_rpc_server.py <path-to-vibe-engine> [unittest args]
(registered with CTest; settings go to a temporary HOME, never to the user's real config).
"""

from __future__ import annotations

import json
import os
import queue
import socket
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

from wsclient import ConnectionClosed, HandshakeError, WebSocketClient  # noqa: E402

ENGINE_EXE: str = ""
STARTUP_TIMEOUT_S = 30.0
QUIET_S = 0.5  # how long "no message arrives" is observed
SHUTDOWN_TIMEOUT_S = 5.0
KILL_TIMEOUT_S = 15.0  # Engine.stop(): bounded waits, so a stuck engine cannot hang the test process
MIB = 1024 * 1024
MAX_INCOMING_MESSAGE_BYTES = 4 * MIB  # RpcServerOptions defaults
MAX_OUTGOING_QUEUE_BYTES = 8 * MIB
KERNEL_BUFFER_ALLOWANCE = 16 * MIB  # loopback send + receive buffers (Linux autotuning: up to ~10 MiB)


def isolated_env(home: str) -> dict[str, str]:
    """The environment of an engine that keeps its settings, recovery copies and temp files in `home`."""
    env = dict(os.environ)
    env["HOME"] = home
    env["XDG_CONFIG_HOME"] = os.path.join(home, ".config")
    env["APPDATA"] = os.path.join(home, "AppData")
    # T-086: recovery copies go to the local app data folder on Windows.
    env["LOCALAPPDATA"] = os.path.join(home, "AppData", "Local")
    # T-018: the engine's temp files also stay in this per-process folder.
    for name in ("TMPDIR", "TMP", "TEMP"):
        env[name] = home
    env.pop("DISPLAY", None)
    return env


class Engine:
    """A running `vibe-engine --headless --port 0`; the port is read from its VIBE_RPC_PORT line."""

    def __init__(self, extra_args: list[str] | None = None, home: str | None = None) -> None:
        # T-086: `home` reuses a HOME folder that the caller owns (an engine restarted after a kill); otherwise a
        # fresh temporary one is created and removed by stop().
        self._home = tempfile.TemporaryDirectory(prefix="vibe-rpc-") if home is None else None
        self.home = home if home is not None else self._home.name  # type: ignore[union-attr]
        # With --exit-on-stdin-eof the engine gets a stdin pipe of its own (as from the MCP server, spawnedEngine.ts):
        # close_stdin() is then the clean shutdown request on every platform.
        args = [ENGINE_EXE, "--headless", "--port", "0", *(extra_args or [])]
        self.proc = subprocess.Popen(
            args,
            stdin=subprocess.PIPE if "--exit-on-stdin-eof" in args else None,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            env=isolated_env(self.home),
            text=True,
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
                self.stop()
                raise RuntimeError("engine did not print VIBE_RPC_PORT in time:\n" + "".join(self.output))
            if line is None:
                self.stop()
                raise RuntimeError("engine exited before listening:\n" + "".join(self.output))
            if line.startswith("VIBE_RPC_PORT="):
                self.port = int(line.strip().split("=", 1)[1])

    def connect(self, origin: str | None = None, **kwargs: object) -> WebSocketClient:
        return WebSocketClient("127.0.0.1", self.port, origin=origin, **kwargs)  # type: ignore[arg-type]

    def terminate(self) -> tuple[int | None, float]:
        """Sends SIGTERM (Windows: TerminateProcess, there is no SIGTERM delivery to console apps) and waits
        up to SHUTDOWN_TIMEOUT_S; returns (exit code or None, seconds taken)."""
        start = time.monotonic()
        self.proc.terminate()
        try:
            code: int | None = self.proc.wait(timeout=SHUTDOWN_TIMEOUT_S)
        except subprocess.TimeoutExpired:
            code = None
        return code, time.monotonic() - start

    def close_stdin(self) -> tuple[int | None, float]:
        """Closes the engine's stdin pipe (--exit-on-stdin-eof: the clean shutdown request, also on Windows) and
        waits up to SHUTDOWN_TIMEOUT_S; returns (exit code or None, seconds taken)."""
        assert self.proc.stdin is not None, "the engine was started without --exit-on-stdin-eof"
        start = time.monotonic()
        try:
            self.proc.stdin.close()
        except OSError:
            pass
        try:
            code: int | None = self.proc.wait(timeout=SHUTDOWN_TIMEOUT_S)
        except subprocess.TimeoutExpired:
            code = None
        return code, time.monotonic() - start

    def stop(self) -> None:
        """Ends the engine with bounded waits only (terminate, then kill). The output pipe is closed only
        once the pump thread has seen EOF: closing a buffered pipe that another thread is reading blocks
        until that read returns."""
        if self.proc.poll() is None:
            self.proc.terminate()
            try:
                self.proc.wait(timeout=KILL_TIMEOUT_S)
            except subprocess.TimeoutExpired:
                self.proc.kill()
                try:
                    self.proc.wait(timeout=KILL_TIMEOUT_S)
                except subprocess.TimeoutExpired:
                    print(f"\nwarning: engine pid {self.proc.pid} did not exit after kill", file=sys.stderr)
        if self.proc.stdin is not None and not self.proc.stdin.closed:
            try:
                self.proc.stdin.close()
            except OSError:
                pass
        self._pump.join(timeout=KILL_TIMEOUT_S)
        if self.proc.stdout is not None and not self._pump.is_alive():
            self.proc.stdout.close()
        if self._home is not None:
            self._home.cleanup()


def non_loopback_ipv4_addresses() -> list[str]:
    """IPv4 addresses of this machine that are not loopback (may be empty)."""
    found: set[str] = set()
    try:  # address of the default route; a UDP connect sends no packets
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
            s.connect(("192.0.2.1", 9))
            found.add(s.getsockname()[0])
    except OSError:
        pass
    try:
        for info in socket.getaddrinfo(socket.gethostname(), None, socket.AF_INET):
            found.add(info[4][0])
    except OSError:
        pass
    return sorted(a for a in found if not a.startswith("127.") and a != "0.0.0.0")


def registered(client: WebSocketClient) -> WebSocketClient:
    """Completes one request on `client`. The handshake finishes on the client side before the server has
    registered the connection for broadcasts, so a client that must observe a notification caused by another
    client first does a round trip (seen under `ctest -j8` load, T-018)."""
    if "result" not in client.call("project.get", timeout=10):
        raise AssertionError("project.get failed")
    return client


class RpcServerTests(unittest.TestCase):
    engine: Engine

    @classmethod
    def setUpClass(cls) -> None:
        cls.engine = Engine()

    @classmethod
    def tearDownClass(cls) -> None:
        cls.engine.stop()

    def connect(self, origin: str | None = None, **kwargs: object) -> WebSocketClient:
        client = self.engine.connect(origin, **kwargs)
        self.addCleanup(client.close)
        return client

    def observer(self) -> WebSocketClient:
        """A connected client that the server has registered for broadcasts (see registered())."""
        return registered(self.connect())

    def setUp(self) -> None:
        # Every test starts from a fresh default project (project.changed notifications it causes are
        # drained by this temporary client only).
        client = self.engine.connect()
        try:
            self.assertIn("result", client.call("project.new", {}))
            # The server sends the response before it broadcasts project.changed. Wait for that broadcast
            # here, otherwise a client that the test connects next can still receive it (seen under
            # `ctest -j8` load, T-018).
            notification = client.recv_json()
            self.assertEqual(notification.get("method"), "project.changed", notification)
        finally:
            client.close()

    # -- AC1 ------------------------------------------------------------------------------------

    def test_ac1_project_get_returns_valid_jsonrpc_result(self) -> None:
        client = self.connect()
        client.send_json({"jsonrpc": "2.0", "id": 1, "method": "project.get"})
        response = client.recv_json()
        self.assertEqual(set(response), {"jsonrpc", "id", "result"}, response)
        self.assertEqual(response["jsonrpc"], "2.0")
        self.assertEqual(response["id"], 1)
        project = response["result"]
        self.assertEqual(project["tempoBpm"], 120)
        self.assertEqual(project["timeSignature"], {"numerator": 4, "denominator": 4})
        self.assertEqual(project["tracks"], [])

        # String ids and explicit empty params work too.
        client.send_json({"jsonrpc": "2.0", "id": "abc", "method": "project.get", "params": {}})
        self.assertEqual(client.recv_json()["id"], "abc")

    def test_ac1_jsonrpc_errors(self) -> None:
        client = self.connect()
        cases = [
            ("{not json", -32700, None),
            ('[{"jsonrpc": "2.0", "id": 1, "method": "project.get"}]', -32600, None),  # batch: rejected
            ('{"jsonrpc": "1.0", "id": 2, "method": "project.get"}', -32600, 2),
            ('{"jsonrpc": "2.0", "id": 3, "method": "no.such"}', -32601, 3),
            ('{"jsonrpc": "2.0", "id": 4, "method": "project.new", "params": {"tempoBpm": 5}}', -32602, 4),
            ('{"jsonrpc": "2.0", "id": 5, "method": "project.get", "params": [1]}', -32602, 5),
        ]
        for text, code, response_id in cases:
            with self.subTest(text=text):
                client.send_text(text)
                response = client.recv_json()
                self.assertEqual(response["jsonrpc"], "2.0")
                self.assertEqual(response["id"], response_id)
                self.assertEqual(response["error"]["code"], code, response)
                self.assertIsInstance(response["error"]["message"], str)

        client.send_text('{"jsonrpc": "2.0", "id": 6, "method": "no.such"}')
        self.assertEqual(client.recv_json()["error"]["data"]["code"], "unknown_command")
        client.send_text('{"jsonrpc": "2.0", "id": 7, "method": "project.new", "params": {"tempoBpm": 5}}')
        data = client.recv_json()["error"]["data"]
        self.assertEqual(data["code"], "invalid_params")
        self.assertEqual(data["path"], "params.tempoBpm")

    def test_ac1_notification_requests_get_no_response(self) -> None:
        client = self.connect()
        client.send_json({"jsonrpc": "2.0", "method": "project.get"})
        client.send_json({"jsonrpc": "2.0", "method": "no.such"})
        client.expect_nothing(QUIET_S)
        self.assertIn("result", client.call("project.get"))

    # -- AC2 ------------------------------------------------------------------------------------

    def test_ac2_refuses_connections_from_non_loopback_addresses(self) -> None:
        # The server answers on loopback...
        self.assertIn("result", self.connect().call("project.get"))

        addresses = non_loopback_ipv4_addresses()
        if not addresses:
            self.skipTest("this machine has no non-loopback IPv4 address to test with")

        for address in addresses:
            with self.subTest(address=address):
                try:
                    client = WebSocketClient(address, self.engine.port, timeout=5)
                except (ConnectionRefusedError, HandshakeError, ConnectionClosed) as error:
                    # refused: TCP connect fails because the socket is bound to 127.0.0.1 only
                    print(f"\nOK: connection via {address}:{self.engine.port} refused ({error!r})", file=sys.stderr)
                    continue
                except OSError as error:
                    # e.g. unreachable / reset: also not a successful connection
                    print(f"connect via {address}: {error!r}", file=sys.stderr)
                    continue
                # Defence in depth: if a connection were accepted, the server must close it unanswered.
                try:
                    client.send_json({"jsonrpc": "2.0", "id": 1, "method": "project.get"})
                    with self.assertRaises(ConnectionClosed):
                        client.recv_json(timeout=5)
                finally:
                    client.close()
                self.fail(f"WebSocket handshake via non-loopback address {address} succeeded")

    def test_ac2_origin_policy(self) -> None:
        # T-012: https://juce.backend / juce://juce.backend are the desktop app's WebView origins.
        for origin in ("http://localhost:5173", "http://127.0.0.1:8080", "https://juce.backend", "juce://juce.backend", None):
            with self.subTest(origin=origin):
                self.assertIn("result", self.connect(origin).call("project.get"))

        for origin in ("http://evil.example", "null", "http://localhost.evil.example", "file://", "https://vibe.localhost"):
            with self.subTest(origin=origin):
                client = self.connect(origin)
                client.send_json({"jsonrpc": "2.0", "id": 1, "method": "project.get"})
                with self.assertRaises(ConnectionClosed) as ctx:
                    client.recv_json(timeout=5)
                self.assertEqual(ctx.exception.code, 1008)

    def test_ac2_host_header_policy(self) -> None:
        port = self.engine.port
        for host in (f"127.0.0.1:{port}", f"localhost:{port}", "localhost", f"[::1]:{port}", "LOCALHOST"):
            with self.subTest(host=host):
                self.assertIn("result", self.connect(host_header=host).call("project.get"))

        for host in ("evil.example", f"evil.example:{port}", f"127.0.0.1.evil.example:{port}", "vibe.localhost", ""):
            with self.subTest(host=host):
                client = self.connect(host_header=host)
                client.send_json({"jsonrpc": "2.0", "id": 1, "method": "project.get"})
                with self.assertRaises(ConnectionClosed) as ctx:
                    client.recv_json(timeout=5)
                self.assertEqual(ctx.exception.code, 1008)

    # -- limits ---------------------------------------------------------------------------------

    def test_limit_incoming_message_size(self) -> None:
        # Exactly at the limit: processed (here: a JSON parse error).
        client = self.connect()
        client.send_text("x" * MAX_INCOMING_MESSAGE_BYTES)
        self.assertEqual(client.recv_json()["error"]["code"], -32700)

        # One byte more: the connection is closed with 1009, nothing is answered.
        big = self.connect()
        padding = "x" * MAX_INCOMING_MESSAGE_BYTES
        big.send_text('{"jsonrpc": "2.0", "id": 1, "method": "project.get", "pad": "' + padding + '"}')
        with self.assertRaises(ConnectionClosed) as ctx:
            big.recv_json(timeout=10)
        self.assertEqual(ctx.exception.code, 1009)

        # Other clients are unaffected.
        self.assertIn("result", client.call("project.get"))

    # -- AC3 ------------------------------------------------------------------------------------

    def test_ac3_mutating_command_notifies_all_clients(self) -> None:
        sender = self.connect()
        others = [self.observer(), self.observer()]

        sender.send_json({"jsonrpc": "2.0", "id": 1, "method": "project.new", "params": {"tempoBpm": 90}})

        # The sender gets its response first, then the notification.
        response = sender.recv_json()
        self.assertEqual(response["id"], 1)
        self.assertEqual(response["result"]["project"]["tempoBpm"], 90)

        notifications = [sender.recv_json()] + [c.recv_json() for c in others]
        for n in notifications:
            self.assertEqual(set(n), {"jsonrpc", "method", "params"}, n)  # no id: a notification
            self.assertEqual(n["jsonrpc"], "2.0")
            self.assertEqual(n["method"], "project.changed")
            self.assertEqual(n["params"]["cause"], "project.new")
            self.assertEqual(n["params"]["project"]["tempoBpm"], 90)
        versions = {n["params"]["version"] for n in notifications}
        self.assertEqual(len(versions), 1, "all clients receive the same version")

        # Another mutating command (edit.undo) bumps the version by one.
        self.assertIn("result", sender.call("edit.undo"))
        n = others[0].recv_json()
        self.assertEqual(n["params"]["cause"], "edit.undo")
        self.assertEqual(n["params"]["version"], versions.pop() + 1)

    def test_ac3_reads_and_failures_do_not_notify(self) -> None:
        sender = self.connect()
        observer = self.observer()
        self.assertIn("result", sender.call("project.get"))
        self.assertIn("error", sender.call("project.new", {"tempoBpm": 5}))
        observer.expect_nothing(QUIET_S)

    def test_t009_track_create_notifies_and_track_not_found_maps_to_32007(self) -> None:
        sender = self.connect()
        observer = self.observer()
        response = sender.call("track.create", {"kind": "midi"})
        track = response["result"]["track"]
        self.assertEqual((track["name"], track["kind"]), ("MIDI 1", "midi"))

        n = observer.recv_json()
        self.assertEqual(n["method"], "project.changed")
        self.assertEqual(n["params"]["cause"], "track.create")
        self.assertEqual(n["params"]["project"]["tracks"], [track])

        error = sender.call("track.delete", {"trackId": "nope"})["error"]
        self.assertEqual(error["code"], -32007)
        self.assertEqual(error["data"]["code"], "track_not_found")
        self.assertEqual(error["data"]["trackId"], "nope")
        observer.expect_nothing(QUIET_S)

    def test_t009_ac2_track_create_is_one_undo_step_over_rpc(self) -> None:
        # Regression: Tracktion's deferred track sort used to become a separate unnamed undo step, so the
        # first edit.undo after track.create changed nothing visible. Pauses let the engine's message loop
        # run asynchronous work between requests, as with a real client.
        client = self.connect()

        def result(method: str, params: dict | None = None) -> dict:
            response = client.call(method, params if params is not None else {})
            self.assertIn("result", response, response)
            time.sleep(0.1)
            return response["result"]

        def track_names() -> list[str]:
            return [t["name"] for t in result("project.get")["tracks"]]

        result("track.create", {"kind": "midi"})
        self.assertEqual(result("edit.undo"), {"applied": True, "description": "track.create"})
        self.assertEqual(track_names(), [])
        self.assertEqual(result("edit.undo"), {"applied": False})

        result("track.create", {"kind": "midi", "name": "One"})
        result("track.create", {"kind": "audio", "name": "Two"})
        self.assertEqual(result("edit.undo"), {"applied": True, "description": "track.create"})
        self.assertEqual(track_names(), ["One"])
        self.assertEqual(result("edit.undo"), {"applied": True, "description": "track.create"})
        self.assertEqual(track_names(), [])
        self.assertEqual(result("edit.undo"), {"applied": False})

        self.assertEqual(result("edit.redo"), {"applied": True, "description": "track.create"})
        self.assertEqual(result("edit.redo"), {"applied": True, "description": "track.create"})
        self.assertEqual(track_names(), ["One", "Two"])
        self.assertEqual(result("edit.redo"), {"applied": False})

    def test_t028_edit_batch_is_one_undo_step_with_one_notification(self) -> None:
        sender = self.connect()
        observer = self.observer()
        batch = {
            "label": "Make tracks",
            "commands": [
                {"method": "track.create", "params": {"kind": "midi", "name": "One"}},
                {"method": "track.create", "params": {"kind": "audio", "name": "Two"}},
            ],
        }
        response = sender.call("edit.batch", batch)
        self.assertIn("result", response, response)
        results = response["result"]["results"]
        self.assertEqual([r["track"]["name"] for r in results], ["One", "Two"])

        n = observer.recv_json()
        self.assertEqual(n["params"]["cause"], "edit.batch")
        self.assertEqual([t["name"] for t in n["params"]["project"]["tracks"]], ["One", "Two"])
        observer.expect_nothing(QUIET_S)  # exactly one project.changed for the whole batch
        time.sleep(0.1)

        self.assertEqual(sender.call("edit.undo")["result"], {"applied": True, "description": "Make tracks"})
        self.assertEqual(sender.call("project.get")["result"]["tracks"], [])
        self.assertEqual(sender.call("edit.undo")["result"], {"applied": False})

        # A failing entry rolls everything back, names its index and sends no notification.
        for _ in range(2):  # both edit.undo calls above (edit.undo always notifies)
            self.assertEqual(observer.recv_json()["params"]["cause"], "edit.undo")
        failing = {"commands": [batch["commands"][0], {"method": "track.delete", "params": {"trackId": "nope"}}]}
        error = sender.call("edit.batch", failing)["error"]
        self.assertEqual(error["code"], -32007)
        self.assertEqual(error["data"]["code"], "track_not_found")
        self.assertEqual((error["data"]["index"], error["data"]["method"]), (1, "track.delete"))
        self.assertEqual(sender.call("project.get")["result"]["tracks"], [])
        observer.expect_nothing(QUIET_S)


    def test_ac3_mutating_notification_request_also_notifies(self) -> None:
        sender = self.connect()
        observer = self.observer()
        sender.send_json({"jsonrpc": "2.0", "method": "project.new", "params": {"tempoBpm": 100}})
        n = observer.recv_json()
        self.assertEqual(n["method"], "project.changed")
        self.assertEqual(n["params"]["project"]["tempoBpm"], 100)


class StalledClientTests(unittest.TestCase):
    """A client that never reads must not block the engine (each test runs its own engine)."""

    # The project these tests broadcast: many tracks with long names make each project.changed
    # notification ~8 KB instead of ~250 bytes, so the byte targets below take ~1/30 of the requests.
    # Per-request cost dominated the run time (24 MiB of tiny notifications took 60-100 s on the Windows
    # Debug CI runner, close to the CTest timeout).
    BIG_PROJECT_TRACKS = 64
    BATCH_BYTES = 256 * 1024  # notification bytes per pipelined batch (bounds the overshoot of min_bytes)

    def setUp(self) -> None:
        self.engine = Engine()
        self.addCleanup(self.engine.stop)
        self.load_big_project()

    def load_big_project(self) -> None:
        """Creates the tracks, saves and reopens the project, so the undo history is empty: every
        edit.undo is then a cheap no-op that still broadcasts the whole project."""
        client = self.engine.connect()
        try:
            for i in range(self.BIG_PROJECT_TRACKS):
                name = f"{i:03d} " + "x" * 60  # maxTrackNameLength = 64
                self.assertIn("result", client.call("track.create", {"kind": "midi", "name": name}, timeout=10))
            path = os.path.join(self.engine.home, "stalled.vibe")
            self.assertIn("result", client.call("project.save", {"path": path}, timeout=30))
            self.assertIn("result", client.call("project.open", {"path": path}, timeout=30))
        finally:
            client.close()

    def pump_notifications(self, worker: WebSocketClient, min_bytes: int) -> int:
        """Worker sends pipelined mutating requests (each broadcasts project.changed to every client)
        until at least `min_bytes` of notifications were broadcast; every response must arrive in time."""
        start = time.monotonic()
        broadcast = 0
        next_id = 1
        notification_bytes = 256  # first estimate; then the size of the last notification
        while broadcast < min_bytes:
            batch = max(1, min(500, self.BATCH_BYTES // notification_bytes))
            for i in range(batch):
                worker.send_json({"jsonrpc": "2.0", "id": next_id + i, "method": "edit.undo"})
            pending = set(range(next_id, next_id + batch))
            next_id += batch
            while pending:
                text = worker.recv_text(timeout=10)  # socket.timeout here = the engine stalled
                message = json.loads(text)
                if "id" in message:
                    self.assertIn("result", message)
                    pending.discard(message["id"])
                else:
                    notification_bytes = len(text.encode("utf-8"))
                    broadcast += notification_bytes
        print(
            f"\n  pumped {broadcast / MIB:.1f} MiB in {next_id - 1} requests, {time.monotonic() - start:.1f} s",
            file=sys.stderr,
        )
        return broadcast

    def assert_terminates_promptly(self) -> None:
        code, seconds = self.engine.terminate()
        self.assertIsNotNone(code, f"engine did not exit within {SHUTDOWN_TIMEOUT_S} s of SIGTERM")
        if os.name != "nt":
            # Windows: TerminateProcess sets its own exit code, so only the prompt exit is checked there
            # (like tests/scripts/check_headless.py).
            self.assertEqual(code, 0, "".join(self.engine.output))
        self.assertLess(seconds, SHUTDOWN_TIMEOUT_S)

    def test_stalled_client_does_not_block_others_and_sigterm_exits(self) -> None:
        stalled = self.engine.connect(receive_buffer=4096)
        self.addCleanup(stalled.close)
        registered(stalled)
        worker = self.engine.connect()
        self.addCleanup(worker.close)

        # More than the kernel socket buffers hold (the stalled client's sender is blocked), but less than
        # its outbound queue limit (it stays connected).
        self.pump_notifications(worker, 6 * MIB)

        late = self.engine.connect()
        self.addCleanup(late.close)
        self.assertIn("result", late.call("project.get", timeout=10))

        self.assert_terminates_promptly()

    def test_stalled_client_is_closed_when_its_outbound_queue_overflows(self) -> None:
        # Default receive buffer: a small one would also shrink the TCP window, and draining the
        # in-flight data below would then take minutes.
        stalled = self.engine.connect()
        self.addCleanup(stalled.close)
        registered(stalled)
        worker = self.engine.connect()
        self.addCleanup(worker.close)

        # Queue limit plus a generous allowance for what the kernel socket buffers of both ends hold.
        sent = self.pump_notifications(worker, MAX_OUTGOING_QUEUE_BYTES + KERNEL_BUFFER_ALLOWANCE)

        # The stalled client now reads: it gets what was already in flight, then the connection ends
        # (a truncated frame and EOF, a reset, or a close frame), long before everything was delivered.
        received = 0
        # (Windows may report the dropped connection as ConnectionAbortedError.)
        with self.assertRaises((ConnectionClosed, ConnectionResetError, ConnectionAbortedError)):
            while True:
                received += len(stalled.recv_text(timeout=10).encode("utf-8"))
        self.assertLess(received, sent - MAX_OUTGOING_QUEUE_BYTES)

        self.assertIn("result", worker.call("project.get", timeout=10))
        self.assert_terminates_promptly()


def main() -> int:
    global ENGINE_EXE
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    ENGINE_EXE = sys.argv.pop(1)
    result = unittest.main(exit=False, verbosity=2).result
    return 0 if result.wasSuccessful() else 1


if __name__ == "__main__":
    sys.exit(main())
