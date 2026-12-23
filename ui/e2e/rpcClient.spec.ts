// Node-only tests of EngineClient behaviour that the real engine cannot provoke (no browser page used).
import { expect, test } from "@playwright/test";
import { EngineClient, RpcError, RpcTimeoutError } from "../src/engine/rpcClient";

/** A WebSocket stand-in that opens immediately and never answers anything it is sent. */
class SilentWebSocket {
  onopen: (() => void) | null = null;
  onmessage: ((event: MessageEvent) => void) | null = null;
  onclose: (() => void) | null = null;
  onerror: (() => void) | null = null;
  readonly sent: string[] = [];

  constructor(readonly url: string) {
    setTimeout(() => this.onopen?.(), 0);
  }

  send(data: string): void {
    this.sent.push(data);
  }

  close(): void {
    setTimeout(() => this.onclose?.(), 0);
  }
}

// The fake implements the subset of WebSocket that EngineClient uses.
const silentWebSocket = SilentWebSocket as unknown as typeof WebSocket;

test("T-011 rpcClient call() rejects with RpcTimeoutError when the engine never answers", async () => {
  const client = new EngineClient("ws://fake", { reconnect: false, webSocket: silentWebSocket });
  await client.connect();
  try {
    const started = performance.now();
    const error: unknown = await client.call("track.list", {}, { timeoutMs: 100 }).catch((e: unknown) => e);
    expect(error).toBeInstanceOf(RpcTimeoutError);
    expect(error).toBeInstanceOf(RpcError);
    expect((error as RpcError).message).toBe("track.list timed out after 100 ms");
    expect(performance.now() - started).toBeGreaterThanOrEqual(95);
  } finally {
    client.close();
  }
});

test("T-011 rpcClient call() uses the client-wide default timeout", async () => {
  const client = new EngineClient("ws://fake", {
    reconnect: false,
    webSocket: silentWebSocket,
    callTimeoutMs: 50,
  });
  await client.connect();
  try {
    await expect(client.call("track.list", {})).rejects.toThrow("track.list timed out after 50 ms");
  } finally {
    client.close();
  }
});

test("T-011 rpcClient close() rejects a pending call without waiting for its timeout", async () => {
  const client = new EngineClient("ws://fake", { reconnect: false, webSocket: silentWebSocket });
  await client.connect();
  const pending = client.call("track.list", {}, { timeoutMs: 60_000 });
  client.close();
  await expect(pending).rejects.toThrow("connection closed");
});
