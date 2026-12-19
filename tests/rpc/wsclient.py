"""Minimal WebSocket client (RFC 6455, client side) using only the Python standard library.

Enough for the engine's JSON-RPC integration tests: handshake with optional Origin header, masked text
frames, receiving text/close/ping frames. No extensions, no TLS.
"""

from __future__ import annotations

import base64
import hashlib
import json
import os
import socket
import struct
import time

GUID = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"

OP_CONT, OP_TEXT, OP_BINARY, OP_CLOSE, OP_PING, OP_PONG = 0x0, 0x1, 0x2, 0x8, 0x9, 0xA


class HandshakeError(Exception):
    """The server did not accept the WebSocket upgrade."""


class ConnectionClosed(Exception):
    """The server closed the connection (close frame or EOF)."""

    def __init__(self, code: int | None, reason: str) -> None:
        super().__init__(f"connection closed (code={code}, reason={reason!r})")
        self.code = code
        self.reason = reason


class WebSocketClient:
    def __init__(
        self,
        host: str,
        port: int,
        origin: str | None = None,
        timeout: float = 10.0,
        host_header: str | None = None,
        receive_buffer: int | None = None,
        path: str = "/",
    ) -> None:
        """``host_header`` overrides the Host header (default "host:port"); ``receive_buffer`` sets
        SO_RCVBUF (a small value makes a client that never reads stall the server quickly); ``path`` is the
        request-target, e.g. "/?access=read" (T-024)."""
        self.sock = socket.create_connection((host, port), timeout=timeout)
        if receive_buffer is not None:
            self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, receive_buffer)
        self._buffer = b""
        key = base64.b64encode(os.urandom(16)).decode()
        lines = [
            f"GET {path} HTTP/1.1",
            f"Host: {host_header if host_header is not None else f'{host}:{port}'}",
            "Upgrade: websocket",
            "Connection: Upgrade",
            f"Sec-WebSocket-Key: {key}",
            "Sec-WebSocket-Version: 13",
        ]
        if origin is not None:
            lines.append(f"Origin: {origin}")
        self.sock.sendall(("\r\n".join(lines) + "\r\n\r\n").encode())

        while b"\r\n\r\n" not in self._buffer:
            chunk = self.sock.recv(4096)
            if not chunk:
                raise HandshakeError("connection closed during handshake")
            self._buffer += chunk
        head, self._buffer = self._buffer.split(b"\r\n\r\n", 1)
        status, *header_lines = head.decode("latin-1").split("\r\n")
        if " 101 " not in status + " ":
            raise HandshakeError(f"unexpected status: {status}")
        headers = {k.strip().lower(): v.strip() for k, v in (h.split(":", 1) for h in header_lines if ":" in h)}
        expected = base64.b64encode(hashlib.sha1((key + GUID).encode()).digest()).decode()
        if headers.get("sec-websocket-accept") != expected:
            raise HandshakeError("bad Sec-WebSocket-Accept")
        self._next_id = 1

    # -- framing ---------------------------------------------------------------------------------

    def _send_frame(self, opcode: int, payload: bytes) -> None:
        header = bytes([0x80 | opcode])
        n = len(payload)
        if n < 126:
            header += bytes([0x80 | n])
        elif n < 65536:
            header += bytes([0x80 | 126]) + struct.pack("!H", n)
        else:
            header += bytes([0x80 | 127]) + struct.pack("!Q", n)
        mask = os.urandom(4)
        key = (mask * (n // 4 + 1))[:n]
        masked = (int.from_bytes(payload, "big") ^ int.from_bytes(key, "big")).to_bytes(n, "big")
        self.sock.sendall(header + mask + masked)

    def _read_exact(self, n: int) -> bytes:
        while len(self._buffer) < n:
            chunk = self.sock.recv(65536)
            if not chunk:
                raise ConnectionClosed(None, "EOF")
            self._buffer += chunk
        data, self._buffer = self._buffer[:n], self._buffer[n:]
        return data

    def _read_frame(self) -> tuple[bool, int, bytes]:
        b0, b1 = self._read_exact(2)
        fin, opcode = bool(b0 & 0x80), b0 & 0x0F
        n = b1 & 0x7F
        if n == 126:
            (n,) = struct.unpack("!H", self._read_exact(2))
        elif n == 127:
            (n,) = struct.unpack("!Q", self._read_exact(8))
        mask = self._read_exact(4) if b1 & 0x80 else None
        payload = self._read_exact(n)
        if mask:
            payload = bytes(b ^ mask[i % 4] for i, b in enumerate(payload))
        return fin, opcode, payload

    def send_text(self, text: str) -> None:
        self._send_frame(OP_TEXT, text.encode("utf-8"))

    def send_binary(self, data: bytes) -> None:
        self._send_frame(OP_BINARY, data)

    def recv_text(self, timeout: float = 10.0) -> str:
        """Next text message. Raises ConnectionClosed on close, socket.timeout if nothing arrives."""
        self.sock.settimeout(timeout)
        parts: list[bytes] = []
        while True:
            fin, opcode, payload = self._read_frame()
            if opcode == OP_CLOSE:
                code = struct.unpack("!H", payload[:2])[0] if len(payload) >= 2 else None
                reason = payload[2:].decode("utf-8", "replace")
                try:
                    self._send_frame(OP_CLOSE, payload[:2])
                except OSError:
                    pass
                raise ConnectionClosed(code, reason)
            if opcode == OP_PING:
                self._send_frame(OP_PONG, payload)
                continue
            if opcode == OP_PONG:
                continue
            parts.append(payload)
            if fin:
                return b"".join(parts).decode("utf-8")

    # -- JSON-RPC helpers ------------------------------------------------------------------------

    def send_json(self, value: object) -> None:
        self.send_text(json.dumps(value))

    def recv_json(self, timeout: float = 10.0) -> dict:
        return json.loads(self.recv_text(timeout))

    def call(self, method: str, params: dict | None = None, timeout: float = 30.0) -> dict:
        """Sends a request and returns its response, skipping notifications received meanwhile."""
        request_id = self._next_id
        self._next_id += 1
        request: dict = {"jsonrpc": "2.0", "id": request_id, "method": method}
        if params is not None:
            request["params"] = params
        self.send_json(request)
        deadline = time.monotonic() + timeout
        while True:
            message = self.recv_json(max(0.1, deadline - time.monotonic()))
            if message.get("id") == request_id and "method" not in message:
                return message

    def expect_nothing(self, seconds: float) -> None:
        """Asserts that no message arrives within ``seconds``."""
        try:
            message = self.recv_text(seconds)
        except (socket.timeout, TimeoutError):
            return
        raise AssertionError(f"unexpected message: {message}")

    def close(self) -> None:
        try:
            self._send_frame(OP_CLOSE, struct.pack("!H", 1000))
        except OSError:
            pass
        self.sock.close()
