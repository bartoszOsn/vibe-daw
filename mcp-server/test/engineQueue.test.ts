// T-209: several analyses, renders and exports of an agent run one after another (slow fake engine).
import { Client } from "@modelcontextprotocol/sdk/client/index.js";
import type { RequestOptions } from "@modelcontextprotocol/sdk/shared/protocol.js";
import { InMemoryTransport } from "@modelcontextprotocol/sdk/inMemory.js";
import type { CallToolResult } from "@modelcontextprotocol/sdk/types.js";
import { afterEach, describe, expect, it } from "vitest";
import { WebSocketServer, type WebSocket } from "ws";
import { describe as describeTool } from "../src/describeTool.js";
import { EngineClient } from "../src/engineClient.js";
import { QUEUED_COMMANDS, type QueueLimits } from "../src/engineQueue.js";
import { createMcpServer } from "../src/server.js";
import { buildTools } from "../src/tools.js";

interface EngineRequest {
  id: number;
  method: string;
  params: Record<string, unknown>;
}

/**
 * An engine that does one thing at a time, as the real one: a render takes `renderMs` (or its param `start`, used as a
 * number of ms), and everything that arrives meanwhile is answered after it. `reads` are answered at once.
 */
class SlowEngine {
  /** Methods in the order of arrival, with the param `start` of renders. */
  readonly received: string[] = [];
  renderMs = 100;
  hangs = false;
  private busy: Promise<void> = Promise.resolve();
  private readonly sockets = new Set<WebSocket>();

  private constructor(private readonly server: WebSocketServer) {
    server.on("connection", (socket) => {
      this.sockets.add(socket);
      socket.on("message", (data: Buffer) => {
        this.onRequest(socket, JSON.parse(data.toString()) as EngineRequest);
      });
    });
  }

  static async start(): Promise<SlowEngine> {
    const server = new WebSocketServer({ host: "127.0.0.1", port: 0 });
    await new Promise((resolve) => server.once("listening", resolve));
    return new SlowEngine(server);
  }

  get url(): string {
    const address = this.server.address();
    if (address === null || typeof address === "string") throw new Error("no TCP address");
    return `ws://127.0.0.1:${address.port}`;
  }

  private onRequest(socket: WebSocket, { id, method, params }: EngineRequest): void {
    const start = params["start"];
    this.received.push(typeof start === "number" ? `${method} ${start}` : method);
    const ms = !QUEUED_COMMANDS.has(method) ? 0 : typeof start === "number" ? start : this.renderMs;
    this.busy = this.busy.then(async () => {
      if (this.hangs) await new Promise(() => undefined);
      await delay(ms);
      socket.send(JSON.stringify({ jsonrpc: "2.0", id, result: { method, start } }));
    });
  }

  dropConnections(): void {
    for (const socket of this.sockets) socket.terminate();
    this.sockets.clear();
    this.busy = Promise.resolve();
  }

  async stop(): Promise<void> {
    this.dropConnections();
    await new Promise<void>((resolve) => {
      this.server.close(() => {
        resolve();
      });
    });
  }
}

function delay(ms: number): Promise<void> {
  return new Promise((resolve) => setTimeout(resolve, ms));
}

const cleanups: (() => Promise<void> | void)[] = [];
afterEach(async () => {
  for (const cleanup of cleanups.splice(0).reverse()) await cleanup();
});

interface Setup {
  fake: SlowEngine;
  client: Client;
  call: (name: string, args?: Record<string, unknown>, options?: RequestOptions) => Promise<CallToolResult>;
}

async function setup(queueLimits: Partial<QueueLimits>, requestTimeoutMs = 5_000): Promise<Setup> {
  const fake = await SlowEngine.start();
  const engine = new EngineClient({ url: fake.url, requestTimeoutMs });
  const server = createMcpServer(engine, buildTools(), { queueLimits });
  const client = new Client({ name: "test", version: "1" });
  const [clientSide, serverSide] = InMemoryTransport.createLinkedPair();
  await Promise.all([server.connect(serverSide), client.connect(clientSide)]);
  cleanups.push(async () => {
    await client.close();
    engine.close();
    await fake.stop();
  });
  return {
    fake,
    client,
    call: async (name, args = {}, options = {}) =>
      (await client.callTool({ name, arguments: args }, undefined, options)) as CallToolResult,
  };
}

interface ToolError {
  code: string;
  message: string;
  data?: { waitedMs: number; ranMs: number };
}

function errorOf(result: CallToolResult): ToolError {
  expect(result.isError, JSON.stringify(result)).toBe(true);
  const [first] = result.content;
  if (first?.type !== "text") throw new Error("expected text");
  return (JSON.parse(first.text) as { error: ToolError }).error;
}

/** Waits until the engine has got `count` requests. */
async function arrived(fake: SlowEngine, count: number): Promise<void> {
  await expect.poll(() => fake.received.length, { timeout: 5_000, interval: 5 }).toBeGreaterThanOrEqual(count);
}

describe("T-209 parallel analyses", () => {
  it("T-209 AC1 four analyses that take longer than one limit together all succeed, in order", async () => {
    const { fake, call } = await setup({ runMs: 900 });
    fake.renderMs = 300;
    const finished: number[] = [];
    const began = Date.now();
    const calls = [1, 2, 3, 4].map(async (end) => {
      const result = await call("analyze_audio", { end });
      finished.push(end);
      return result;
    });
    await arrived(fake, 1);
    // A quick command reaches the engine while the first analysis runs, before the three that wait.
    await call("get_transport");
    expect(fake.received.slice(0, 2)).toEqual(["analysis.analyze", "transport.get"]);
    for (const result of await Promise.all(calls)) expect(result.isError ?? false).toBe(false);
    expect(Date.now() - began).toBeGreaterThan(900);
    expect(finished).toEqual([1, 2, 3, 4]);
    expect(fake.received.filter((method) => method === "analysis.analyze")).toHaveLength(4);
  });

  it("T-209 AC1 analysis, audition, render and export share one queue", async () => {
    const { fake, call } = await setup({});
    fake.renderMs = 50;
    const calls = [
      call("analyze_audio"),
      call("audition_plugin", { pluginId: "synth" }),
      call("render_project", { path: "/a.wav" }),
      call("export_audio", { path: "/a.mp3", format: "mp3" }),
    ];
    await arrived(fake, 1);
    await delay(20);
    expect(fake.received).toEqual(["analysis.analyze"]);
    await Promise.all(calls);
    expect(fake.received).toEqual(["analysis.analyze", "analysis.audition", "project.render", "export.audio"]);
  });

  it("T-209 what is not queued reaches the engine in the order in which the agent sent it", async () => {
    const { fake, call } = await setup({});
    fake.renderMs = 20;
    // The first call opens the connection, the second round uses an open one.
    for (let round = 0; round < 2; ++round) {
      fake.received.length = 0;
      await Promise.all([
        call("set_volume_mixer", { trackId: "t", volumeDb: -6 }),
        call("analyze_audio"),
        call("set_pan_mixer", { trackId: "t", pan: 0 }),
      ]);
      expect(fake.received).toEqual(["mixer.setVolume", "analysis.analyze", "mixer.setPan"]);
    }
  });

  it("T-209 a result says which changes were sent while the call waited", async () => {
    const { fake, client, call } = await setup({});
    const first = call("analyze_audio");
    const second = call("analyze_audio");
    await arrived(fake, 1);
    await Promise.all([call("get_project"), call("set_volume_mixer"), call("set_volume_mixer")]);
    const third = call("analyze_audio");
    expect((await first).structuredContent).not.toHaveProperty("note");
    const result = await second;
    expect(result.structuredContent?.["note"]).toMatch(/^This call waited .* s for others\. .*: set_volume_mixer\.$/);
    // Also for clients that read only the text.
    expect(JSON.stringify(result.content)).toContain("This call waited");
    // The server's instructions warn about it, too.
    expect(client.getInstructions()).toContain("also gets the changes sent after it");
    // This one was sent after the change, so there is nothing to say.
    expect((await third).structuredContent).not.toHaveProperty("note");
    const described = describeTool(buildTools(), { tool: "analyze_audio" }).content[0];
    expect(described?.type === "text" ? described.text : "").toContain("Only if the call waited for others");
  });
});

describe("T-209 time limits", () => {
  it("T-209 AC2 a call that runs too long says so, and the next one waits for the engine and works", async () => {
    const { fake, call } = await setup({ runMs: 300 });
    const slow = call("analyze_audio", { start: 800 });
    const next = call("analyze_audio", { start: 1 });
    const error = errorOf(await slow);
    expect(error).toMatchObject({ code: "engine_timeout" });
    expect(error.message).toContain("analyze_audio ran too long");
    expect(error.data?.ranMs).toBeGreaterThanOrEqual(299);
    // The engine is still busy: nothing is sent before it has answered.
    expect(fake.received).toEqual(["analysis.analyze 800"]);
    const later = call("render_project", { path: "/a.wav", start: 2 });
    for (const result of await Promise.all([next, later])) expect(result.isError ?? false).toBe(false);
    expect(fake.received).toEqual(["analysis.analyze 800", "analysis.analyze 1", "project.render 2"]);
  });

  it("T-209 AC2 the time a call waited does not count, and its error names it", async () => {
    const { call } = await setup({ runMs: 600 });
    const first = call("analyze_audio", { start: 300 });
    const error = errorOf(await call("export_audio", { path: "/a.wav", format: "wav", start: 1_000 }));
    expect((await first).isError ?? false).toBe(false);
    expect(error.message).toContain("which does not count");
    expect(error.message).toContain("still writes the file");
    expect(error.data?.waitedMs).toBeGreaterThanOrEqual(200);
    expect(error.data?.ranMs).toBeGreaterThanOrEqual(599);
  });

  it("T-209 AC2 a call that waits for an engine that hangs fails as engine_busy and is never sent", async () => {
    const { fake, call } = await setup({ runMs: 50, stuckMs: 200 });
    fake.hangs = true;
    const [first, second] = await Promise.all([call("analyze_audio"), call("audition_plugin", { pluginId: "synth" })]);
    expect(errorOf(first).code).toBe("engine_timeout");
    const error = errorOf(second);
    expect(error).toMatchObject({ code: "engine_busy", data: { ranMs: 0 } });
    expect(error.message).toContain("was not sent");
    expect(error.message).toContain("busy with analyze_audio");
    expect(fake.received).toEqual(["analysis.analyze"]);
  });

  it("T-209 AC2 the limit for a hanging engine starts again whenever the queue moves", async () => {
    const { call } = await setup({ runMs: 2_000, stuckMs: 800 });
    // The last one waits 900 ms, but never more than 300 ms for the same call.
    const results = await Promise.all([1, 2, 3, 4].map(() => call("analyze_audio", { start: 300 })));
    for (const result of results) expect(result.isError ?? false).toBe(false);
  });

  it("T-209 a quick command that times out names the analysis it waited for", async () => {
    const { fake, call } = await setup({}, 150);
    const analysis = call("analyze_audio", { start: 800 });
    await arrived(fake, 1);
    const [read, edit] = await Promise.all([call("get_project"), call("set_volume_mixer")]);
    expect(errorOf(read)).toMatchObject({ code: "engine_timeout" });
    expect(errorOf(read).message).toContain("busy with analyze_audio");
    expect(errorOf(read).message).not.toContain("carry it out");
    expect(errorOf(edit).message).toContain("may still carry it out");
    expect((await analysis).isError ?? false).toBe(false);
  });
});

describe("T-209 clients and connections that go away", () => {
  it("T-209 a cancelled call leaves the queue; one that runs keeps its place until the engine is done", async () => {
    const { fake, call } = await setup({});
    const [running, waiting] = [new AbortController(), new AbortController()];
    const first = call("analyze_audio", { start: 200 }, { signal: running.signal });
    const second = call("analyze_audio", { start: 2 }, { signal: waiting.signal });
    const third = call("analyze_audio", { start: 3 });
    await arrived(fake, 1);
    running.abort();
    waiting.abort();
    await expect(first).rejects.toThrow();
    await expect(second).rejects.toThrow();
    await delay(50);
    expect(fake.received).toEqual(["analysis.analyze 200"]);
    expect((await third).isError ?? false).toBe(false);
    expect(fake.received).toEqual(["analysis.analyze 200", "analysis.analyze 3"]);
  });

  it("T-209 when the client closes, the calls that wait are not sent any more", async () => {
    const { fake, client, call } = await setup({ progressMs: 10 });
    const options = { onprogress: () => undefined };
    const calls = [50, 1, 1].map((start) => call("analyze_audio", { start }, options).catch(() => "closed"));
    await arrived(fake, 1);
    await client.close();
    expect(await Promise.all(calls)).toEqual(["closed", "closed", "closed"]);
    await delay(120);
    expect(fake.received).toEqual(["analysis.analyze 50"]);
  });

  it("T-209 a lost connection fails the waiting calls too, and the next call connects again", async () => {
    const { fake, call } = await setup({});
    const calls = [1_000, 1, 1].map((start) => call("analyze_audio", { start }));
    await arrived(fake, 1);
    fake.dropConnections();
    const [first, ...others] = (await Promise.all(calls)).map(errorOf);
    expect(first).toMatchObject({ code: "engine_unavailable" });
    for (const error of others) {
      expect(error).toMatchObject({ code: "engine_unavailable" });
      expect(error.message).toContain("was not sent");
    }
    expect(fake.received).toEqual(["analysis.analyze 1000"]);
    expect((await call("analyze_audio", { start: 1 })).isError ?? false).toBe(false);
  });
});

describe("T-209 progress", () => {
  it("T-209 AC3 a client with a progress token gets progress while its call waits and while it runs", async () => {
    const { call } = await setup({ progressMs: 100 });
    const seen: { progress: number; message?: string | undefined }[] = [];
    // The client's own limit is shorter than the call, but starts again with every progress notification.
    const options = {
      timeout: 600,
      resetTimeoutOnProgress: true,
      onprogress: (progress: (typeof seen)[number]) => seen.push(progress),
    };
    const first = call("analyze_audio", { start: 800 });
    expect((await call("audition_plugin", { pluginId: "synth", start: 800 }, options)).isError ?? false).toBe(false);
    await first;
    const messages = seen.map(({ message = "" }) => message);
    const running = messages.findIndex((message) => message.includes("is running"));
    expect(messages.slice(0, running).length).toBeGreaterThanOrEqual(3);
    expect(messages.length - running).toBeGreaterThanOrEqual(3);
    for (const message of messages.slice(0, running)) {
      expect(message).toMatch(/^audition_plugin is waiting \(.* s\), 1 ahead; the engine is busy with analyze_audio/);
    }
    for (const message of messages.slice(running)) expect(message).toMatch(/^audition_plugin is running \(.* s\)$/);
    // MCP: the value must increase with each notification, and there is none after the answer.
    expect(seen.map(({ progress }) => progress)).toEqual(seen.map((_, index) => index + 1));
    await delay(250);
    expect(seen).toHaveLength(messages.length);
  });

  it("T-209 AC3 a client that did not ask gets no progress", async () => {
    const { client, call } = await setup({ progressMs: 10 });
    const methods: string[] = [];
    client.fallbackNotificationHandler = ({ method }) => {
      methods.push(method);
      return Promise.resolve();
    };
    client.removeNotificationHandler("notifications/progress");
    await Promise.all([call("analyze_audio", { start: 60 }), call("analyze_audio", { start: 60 })]);
    expect(methods).toEqual([]);
  });
});
