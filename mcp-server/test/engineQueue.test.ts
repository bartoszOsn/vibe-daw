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
 * As the real engine since T-213: renders run one at a time beside the other commands, each with the project of its
 * arrival. One takes `renderMs`, or its param `start`, used as a number of ms. The other commands run one after another.
 */
class SlowEngine {
  /** Methods in the order of arrival, with the param `start` of renders. */
  readonly received: string[] = [];
  renderMs = 100;
  /** How long project.open takes; it fails for the path "missing". */
  openMs = 0;
  /** How long plugins.scan takes, which holds up every other command. */
  scanMs = 0;
  /** Renders are never answered; everything else is. */
  hangs = false;
  /** The open project, changed by project.open; results name the one they were made of. */
  private project = "A";
  private commands: Promise<void> = Promise.resolve();
  private renders: Promise<void> = Promise.resolve();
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
    const answer = (project: string): void => {
      socket.send(JSON.stringify({ jsonrpc: "2.0", id, result: { method, start, project } }));
    };
    this.commands = this.commands.then(async () => {
      if (QUEUED_COMMANDS.has(method)) {
        const copy = this.project;
        this.renders = this.renders.then(async () => {
          if (this.hangs) await new Promise(() => undefined);
          await delay(typeof start === "number" ? start : this.renderMs);
          answer(copy);
        });
        return;
      }
      if (method === "plugins.scan") await delay(this.scanMs);
      if (method === "project.open") {
        await delay(this.openMs);
        if (params["path"] === "missing") {
          const error = { code: -32000, message: "no such project", data: { code: "not_found" } };
          socket.send(JSON.stringify({ jsonrpc: "2.0", id, error }));
          return;
        }
        this.project = String(params["path"]);
      }
      answer(this.project);
    });
  }

  dropConnections(): void {
    for (const socket of this.sockets) socket.terminate();
    this.sockets.clear();
    this.commands = Promise.resolve();
    this.renders = Promise.resolve();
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
    // A quick command is answered while the first analysis runs, before the three that wait are sent.
    await Promise.all([call("get_transport"), call("set_volume_mixer")]);
    expect(finished).toEqual([]);
    expect(fake.received).toEqual(["analysis.analyze", "transport.get", "mixer.setVolume"]);
    for (const result of await Promise.all(calls)) expect(result.isError ?? false).toBe(false);
    expect(Date.now() - began).toBeGreaterThan(900);
    expect(finished).toEqual([1, 2, 3, 4]);
    expect(fake.received.filter((method) => method === "analysis.analyze")).toHaveLength(4);
  });

  it("T-209 AC1 analysis, audition, masking (T-150), render and export share one queue", async () => {
    const { fake, call } = await setup({});
    fake.renderMs = 50;
    const calls = [
      call("analyze_audio"),
      call("audition_plugin", { pluginId: "synth" }),
      call("detect_masking"),
      call("render_project", { path: "/a.wav" }),
      call("export_audio", { path: "/a.mp3", format: "mp3" }),
    ];
    await arrived(fake, 1);
    await delay(20);
    expect(fake.received).toEqual(["analysis.analyze"]);
    await Promise.all(calls);
    expect(fake.received).toEqual([
      "analysis.analyze",
      "analysis.audition",
      "analysis.masking",
      "project.render",
      "export.audio",
    ]);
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

describe("T-209 what the note names", () => {
  it("T-209 the note leaves out tools that cannot change what is measured", async () => {
    const { fake, call } = await setup({});
    const silent = ["play_transport", "stop_transport", "save_project", "scan_plugins", "set_settings"];
    silent.push("set_color_track", "rename_track", "save_version");
    const calls = [call("analyze_audio"), call("analyze_audio")];
    await arrived(fake, 1);
    for (const name of silent) void call(name).catch(() => undefined);
    const last = call("analyze_audio");
    void call("undo_edit").catch(() => undefined);
    expect((await Promise.all(calls))[1]?.structuredContent?.["note"]).toMatch(/: undo_edit\.$/);
    expect((await last).structuredContent?.["note"]).toMatch(/: undo_edit\.$/);
  });

  it("T-149 the analysis of a file waits like the others, but no change to the project concerns it", async () => {
    const { fake, call } = await setup({});
    const calls = [call("analyze_audio"), call("analyze_file", { filePath: "/a.wav" }), call("analyze_audio")];
    await arrived(fake, 1);
    void call("undo_edit").catch(() => undefined);
    const results = await Promise.all(calls);
    expect(fake.received).toEqual(["analysis.analyze", "edit.undo", "analysis.analyzeFile", "analysis.analyze"]);
    expect(results[1]?.structuredContent).not.toHaveProperty("note");
    expect(results[2]?.structuredContent?.["note"]).toMatch(/: undo_edit\.$/);
  });

  it("T-209 the descriptions, describe_tool and the result schema agree on the note", () => {
    const tools = buildTools();
    for (const command of QUEUED_COMMANDS) {
      const tool = tools.find((candidate) => candidate.command === command);
      expect(tool?.outputSchema?.["properties"]).toHaveProperty("note");
      expect(tool?.description).toMatch(/\n\nReturns .*, note\?\}\./);
    }
  });

  it("T-209 the read-only instructions say that analyses run one at a time", async () => {
    const client = new Client({ name: "test", version: "1" });
    const [clientSide, serverSide] = InMemoryTransport.createLinkedPair();
    const engine = new EngineClient({ url: "ws://127.0.0.1:1" });
    await createMcpServer(engine, buildTools(undefined, { readOnly: true }), { readOnly: true }).connect(serverSide);
    await client.connect(clientSide);
    cleanups.push(() => client.close());
    expect(client.getInstructions()).toContain("Analyses and auditions run one at a time");
  });
});

describe("T-209 commands that replace the project", () => {
  const projectOf = (result: CallToolResult): unknown => {
    expect(result.isError ?? false, JSON.stringify(result)).toBe(false);
    return result.structuredContent?.["project"];
  };

  it("T-209 an export that waits is made of the project that was open when it was sent", async () => {
    const { fake, call } = await setup({});
    fake.renderMs = 50;
    const [, exportA, opened, volume, exportB] = await Promise.all([
      call("analyze_audio"),
      call("export_audio", { path: "/song-A.wav" }),
      call("open_project", { path: "B" }),
      call("set_volume_mixer", { trackId: "t", volumeDb: -6 }),
      call("export_audio", { path: "/song-B.wav" }),
    ]);
    expect(projectOf(exportA)).toBe("A");
    for (const result of [opened, volume, exportB]) expect(projectOf(result)).toBe("B");
    // What was sent after the change belongs to the new project, so it does not overtake either and needs no note.
    expect(fake.received).toEqual([
      "analysis.analyze",
      "export.audio",
      "project.open",
      "mixer.setVolume",
      "export.audio",
    ]);
    for (const result of [exportA, exportB]) expect(result.structuredContent).not.toHaveProperty("note");
  });

  it.each(["new_project", "open_project", "switch_version", "toggle_ab_version", "restore_recovery"])(
    "T-209 %s keeps its place behind the calls that wait",
    async (name) => {
      const { fake, call } = await setup({});
      fake.renderMs = 30;
      const calls = [
        call("analyze_audio"),
        call("render_project", { path: "/a.wav" }),
        call(name),
        call("get_project"),
      ];
      await Promise.all(calls);
      const tool = buildTools().find((candidate) => candidate.name === name);
      expect(fake.received).toEqual(["analysis.analyze", "project.render", tool?.command, "project.get"]);
    },
  );

  it("T-209 a project change does not wait for a render that the engine has, which keeps its project (T-213)", async () => {
    const { fake, call } = await setup({});
    const exported = call("export_audio", { path: "/song-A.wav", start: 400 });
    let ended = false;
    void exported.then(() => (ended = true));
    const opened = call("open_project", { path: "B" });
    const analysis = call("analyze_audio", { start: 1 });
    expect(projectOf(await opened)).toBe("B");
    expect(projectOf(await call("get_project"))).toBe("B");
    expect(ended, "neither the change nor what follows it waits for the export").toBe(false);
    expect(projectOf(await exported)).toBe("A");
    expect(projectOf(await analysis)).toBe("B");
    expect(fake.received).toEqual(["export.audio 400", "project.open", "project.get", "analysis.analyze 1"]);
  });

  it("T-209 after a timeout the project is replaced only when the renders before it are sent", async () => {
    // The limit of the quick command would be over long before the second export is sent, if it started at once.
    const { fake, call } = await setup({ runMs: 100 }, 300);
    const slow = call("export_audio", { path: "/song-A1.wav", start: 800 });
    const second = call("export_audio", { path: "/song-A2.wav", start: 1 });
    const opened = call("open_project", { path: "B" });
    expect(errorOf(await slow).code).toBe("engine_timeout");
    expect(fake.received).toEqual(["export.audio 800"]);
    expect(projectOf(await second)).toBe("A");
    expect(projectOf(await opened)).toBe("B");
  });

  it("T-209 a stop does not wait behind a project change, except after a call that moves the playhead", async () => {
    const { fake, call } = await setup({});
    const calls = [
      call("analyze_audio", { start: 200 }),
      call("analyze_audio", { start: 1 }),
      call("open_project", { path: "B" }),
    ];
    await arrived(fake, 1);
    expect(projectOf(await call("stop_transport"))).toBe("A");
    expect(fake.received).toEqual(["analysis.analyze 200", "transport.stop"]);
    await Promise.all([...calls, call("play_transport"), call("pause_transport")]);
    expect(fake.received.slice(2)).toEqual(["analysis.analyze 1", "project.open", "transport.play", "transport.pause"]);
  });

  it("T-209 a project change that waits for an engine that hangs is never sent, and what follows it neither", async () => {
    const { fake, call } = await setup({ runMs: 50, stuckMs: 200 });
    fake.hangs = true;
    const [, ...others] = await Promise.all([
      call("analyze_audio"),
      call("analyze_audio"),
      call("open_project", { path: "B" }),
      call("set_volume_mixer", { trackId: "t", volumeDb: -6 }),
    ]);
    for (const result of others) {
      expect(errorOf(result).code).toBe("engine_busy");
      expect(errorOf(result).message).toContain("was not sent");
    }
    expect(fake.received).toEqual(["analysis.analyze"]);
  });

  /** The calls behind a project change that did not take place: ended, and never sent. */
  async function expectNotSent(calls: Promise<CallToolResult>[], reason: string): Promise<void> {
    for (const result of await Promise.all(calls)) {
      const error = errorOf(result);
      expect(error).toMatchObject({ code: "not_sent", data: { ranMs: 0 } });
      expect(error.message).toContain(`was not sent, because open_project before it ${reason}`);
    }
  }

  it("T-209 a project change that is cancelled while it waits ends every call sent after it", async () => {
    const { fake, call } = await setup({});
    const cancel = new AbortController();
    const before = [call("analyze_audio", { start: 200 }), call("analyze_audio", { start: 1 })];
    const opened = call("open_project", { path: "B" }, { signal: cancel.signal });
    const behind = [
      call("set_volume_mixer", { trackId: "t", volumeDb: -6 }),
      call("export_audio", { path: "/song-B.wav" }),
      call("get_project"),
    ];
    await arrived(fake, 1);
    await delay(50);
    cancel.abort();
    await expect(opened).rejects.toThrow();
    await expectNotSent(behind, "was cancelled");
    // What is sent now knows that the change is off; what was sent before it is not affected.
    expect(projectOf(await call("get_project"))).toBe("A");
    for (const result of await Promise.all(before)) expect(projectOf(result)).toBe("A");
    expect(fake.received).toEqual(["analysis.analyze 200", "project.get", "analysis.analyze 1"]);
  });

  it("T-209 a client that cancels all its calls one by one changes nothing", async () => {
    const { fake, call } = await setup({});
    const requests: [string, Record<string, unknown>][] = [
      ["analyze_audio", { start: 150 }],
      ["analyze_audio", { start: 1 }],
      ["open_project", { path: "B" }],
      ["delete_track", { trackId: "t" }],
      ["export_audio", { path: "/song-B.wav", start: 1 }],
      ["save_project", {}],
    ];
    const calls = requests.map(([name, args]) => {
      const cancel = new AbortController();
      return { cancel, result: call(name, args, { signal: cancel.signal }).catch(() => "cancelled") };
    });
    await arrived(fake, 1);
    for (const { cancel } of calls) {
      cancel.abort();
      await delay(5); // the cancellations are separate messages
    }
    await Promise.all(calls.map(({ result }) => result));
    await delay(250);
    expect(fake.received).toEqual(["analysis.analyze 150"]);
    expect(projectOf(await call("get_project"))).toBe("A");
  });

  it("T-209 a project change that is cancelled while it runs ends the calls after it, and later ones wait for it", async () => {
    const { fake, call } = await setup({});
    fake.openMs = 200;
    const cancel = new AbortController();
    const opened = call("open_project", { path: "B" }, { signal: cancel.signal });
    const behind = [call("set_volume_mixer", { trackId: "t", volumeDb: -6 }), call("analyze_audio")];
    await arrived(fake, 1);
    cancel.abort();
    await expect(opened).rejects.toThrow();
    await expectNotSent(behind, "was cancelled");
    // The engine opens it all the same.
    const later = call("get_project");
    await delay(50);
    expect(fake.received).toEqual(["project.open"]);
    expect(projectOf(await later)).toBe("B");
  });

  it("T-209 a project change that fails ends every call sent after it", async () => {
    const { fake, call } = await setup({});
    const [first, opened, ...behind] = [
      call("analyze_audio", { start: 50 }),
      call("open_project", { path: "missing" }),
      call("delete_track", { trackId: "t" }),
      call("export_audio", { path: "/song-B.wav" }),
      call("open_project", { path: "C" }),
      call("get_project"),
    ];
    expect(errorOf(await opened)).toMatchObject({ code: "not_found" });
    await expectNotSent(behind, "failed (no such project)");
    expect(projectOf(await first)).toBe("A");
    expect(fake.received).toEqual(["analysis.analyze 50", "project.open"]);
    expect(projectOf(await call("analyze_audio"))).toBe("A");
  });

  it("T-209 a project change that times out ends every call sent after it, and the next one works", async () => {
    const { fake, call } = await setup({}, 200);
    fake.openMs = 350;
    const opened = call("open_project", { path: "B" });
    const behind = [call("delete_track", { trackId: "t" }), call("export_audio", { path: "/song-B.wav" })];
    expect(errorOf(await opened)).toMatchObject({ code: "engine_timeout" });
    expect(errorOf(await opened).message).toContain("may still carry it out");
    await expectNotSent(behind, "timed out");
    expect(fake.received).toEqual(["project.open"]);
    expect(projectOf(await call("analyze_audio"))).toBe("B");
  });

  it("T-209 the time the engine needs to open a project does not count for the render after it", async () => {
    const { fake, call } = await setup({ runMs: 300, progressMs: 100 });
    fake.openMs = 500;
    const messages: string[] = [];
    const onprogress = ({ message = "" }: { message?: string | undefined }): unknown => messages.push(message);
    const opened = call("open_project", { path: "B" });
    const analysis = await call("analyze_audio", { start: 20 }, { onprogress });
    expect(projectOf(analysis)).toBe("B");
    expect(projectOf(await opened)).toBe("B");
    expect(messages[0]).toMatch(/^analyze_audio is waiting \(.* s\), 1 ahead; the engine is busy with open_project/);
  });

  it("T-209 a lost connection fails the project change and what waits behind it", async () => {
    const { fake, call } = await setup({});
    const calls = [
      call("analyze_audio", { start: 1_000 }),
      call("analyze_audio"),
      call("open_project", { path: "B" }),
      call("undo_edit"),
    ];
    await arrived(fake, 1);
    fake.dropConnections();
    for (const result of await Promise.all(calls)) expect(errorOf(result).code).toBe("engine_unavailable");
    expect(fake.received).toEqual(["analysis.analyze 1000"]);
  });

  it("T-209 a project change that waits reports progress, and the instructions explain the order", async () => {
    const { client, call } = await setup({});
    const messages: string[] = [];
    const first = [call("analyze_audio", { start: 100 }), call("analyze_audio", { start: 1 })];
    const onprogress = ({ message = "" }: { message?: string | undefined }): unknown => messages.push(message);
    await call("open_project", { path: "B" }, { onprogress });
    await Promise.all(first);
    expect(messages[0]).toMatch(/^open_project is waiting \(.* s\), 2 ahead; the engine is busy with analyze_audio/);
    expect(client.getInstructions()).toContain("opens another project or version waits for those sent before it");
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

  it("T-209 AC2 a call that joins a queue which has not moved for too long fails at once", async () => {
    const { fake, call } = await setup({ runMs: 50, stuckMs: 1_000 });
    fake.hangs = true;
    expect(errorOf(await call("analyze_audio")).code).toBe("engine_timeout");
    await delay(1_000);
    const began = Date.now();
    expect(errorOf(await call("analyze_audio")).code).toBe("engine_busy");
    expect(Date.now() - began).toBeLessThan(700);
  });

  it("T-209 an export that waited and then ran too long says that its file has the changes sent meanwhile", async () => {
    const { fake, call } = await setup({ runMs: 300 });
    const first = call("analyze_audio", { start: 100 });
    const exported = call("export_audio", { path: "/a.wav", start: 600 });
    await arrived(fake, 1);
    await call("set_volume_mixer", { trackId: "t", volumeDb: -6 });
    const { message } = errorOf(await exported);
    expect(message).toContain("Changes sent meanwhile are probably included: set_volume_mixer.");
    expect(message).toContain("the engine was busy with something else");
    expect((await first).isError ?? false).toBe(false);
  });

  it("T-209 a change that times out may still be carried out, and says so", async () => {
    // Not because of an analysis (T-213), but e.g. during a plugin scan.
    const { fake, call } = await setup({}, 150);
    fake.scanMs = 400;
    const scan = call("scan_plugins");
    await arrived(fake, 1);
    const [read, edit] = await Promise.all([call("get_project"), call("set_volume_mixer")]);
    expect(errorOf(read)).toMatchObject({ code: "engine_timeout" });
    expect(errorOf(read).message).not.toContain("carry it out");
    expect(errorOf(edit).message).toContain("may still carry it out");
    await scan;
  });

  it("T-209 a render that hangs does not hold up quick commands, nor a project change that need not wait", async () => {
    const { fake, call } = await setup({ runMs: 50, stuckMs: 200 });
    fake.hangs = true;
    expect(errorOf(await call("analyze_audio")).code).toBe("engine_timeout");
    await delay(250);
    for (const name of ["get_project", "set_volume_mixer", "open_project"]) {
      expect((await call(name, name === "open_project" ? { path: "B" } : {})).isError ?? false, name).toBe(false);
    }
    expect(errorOf(await call("analyze_audio")).code).toBe("engine_busy");
  });
});

describe("T-209 calls that use the file of a render", () => {
  it("T-209 an import waits until the render of its file is sent, and what follows waits behind it", async () => {
    const { fake, call } = await setup({});
    await Promise.all([
      call("analyze_audio", { start: 100 }),
      call("render_project", { path: "/a.wav", start: 1 }),
      call("set_volume_mixer", { trackId: "t" }),
      call("batch_edit", { commands: [{ method: "clip.importAudio", params: { filePath: "/x/../a.wav" } }] }),
      call("undo_edit"),
    ]);
    // From there the engine keeps the order (T-213-2), so the import does not wait here for the end of the render.
    expect(fake.received).toEqual([
      "analysis.analyze 100",
      "mixer.setVolume",
      "project.render 1",
      "edit.batch",
      "edit.undo",
    ]);
  });

  it("T-209 when the waiting render is cancelled, the import of its file and what follows are not sent", async () => {
    const { fake, call } = await setup({});
    const cancel = new AbortController();
    const analysis = call("analyze_audio", { start: 150 });
    const render = call("render_project", { path: "/a.wav" }, { signal: cancel.signal });
    const behind = [call("import_audio_clip", { filePath: "/a.wav" }), call("undo_edit")];
    await arrived(fake, 1);
    cancel.abort();
    await expect(render).rejects.toThrow();
    for (const result of await Promise.all(behind)) {
      expect(errorOf(result)).toMatchObject({ code: "not_sent" });
      expect(errorOf(result).message).toContain("because render_project before it was cancelled");
    }
    await analysis;
    expect(fake.received).toEqual(["analysis.analyze 150"]);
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
