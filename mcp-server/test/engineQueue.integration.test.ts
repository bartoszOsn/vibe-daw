// T-209: parallel analyses with a real engine, which answers nothing else while it renders.
import { Client } from "@modelcontextprotocol/sdk/client/index.js";
import { InMemoryTransport } from "@modelcontextprotocol/sdk/inMemory.js";
import type { CallToolResult } from "@modelcontextprotocol/sdk/types.js";
import { afterAll, beforeAll, describe, expect, it } from "vitest";
import { EngineClient } from "../src/engineClient.js";
import type { QueueLimits } from "../src/engineQueue.js";
import { createMcpServer } from "../src/server.js";
import { buildTools } from "../src/tools.js";
import {
  childPids,
  engineBinary,
  initializeRaw,
  startEngine,
  startRawMcp,
  waitForExit,
  type RawMcpServer,
  type RunningEngine,
} from "./helpers.js";

type Call = (name: string, args?: Record<string, unknown>) => Promise<CallToolResult>;

function errorOf(result: CallToolResult): { code: string; message: string } {
  const [first] = result.content;
  if (result.isError !== true || first?.type !== "text") throw new Error(`no error: ${JSON.stringify(result)}`);
  return (JSON.parse(first.text) as { error: { code: string; message: string } }).error;
}

describe("T-209 parallel analyses with a real engine", () => {
  let engine: RunningEngine | undefined;
  let trackId = "";
  const closers: (() => Promise<void>)[] = [];

  /** The MCP server in this process, so that its time limits can be shorter than a minute. */
  async function session(queueLimits: Partial<QueueLimits>): Promise<Call> {
    const transport = new EngineClient({ url: engine?.url ?? "" });
    const server = createMcpServer(transport, buildTools(), { queueLimits });
    const client = new Client({ name: "test", version: "1" });
    const [clientSide, serverSide] = InMemoryTransport.createLinkedPair();
    await Promise.all([server.connect(serverSide), client.connect(clientSide)]);
    closers.push(async () => {
      await client.close();
      transport.close();
    });
    return async (name, args = {}) => (await client.callTool({ name, arguments: args })) as CallToolResult;
  }

  const analyze = (call: Call, end: number): Promise<CallToolResult> =>
    call("analyze_audio", { start: 0, end, spectrogram: false });

  /** How long the engine needs for a range (ms); by default the shorter of two runs, because the first may be slow. */
  async function durationOf(call: Call, end: number, runs = 2): Promise<number> {
    const times: number[] = [];
    for (let run = 0; run < runs; ++run) {
      const began = performance.now();
      expect((await analyze(call, end)).isError ?? false).toBe(false);
      times.push(performance.now() - began);
    }
    return Math.min(...times);
  }

  beforeAll(async () => {
    engine = await startEngine();
    const call = await session({});
    const created = await call("create_track", { kind: "midi" });
    ({ id: trackId } = created.structuredContent?.["track"] as { id: string });
    await call("add_instrument_device", { trackId });
    const clip = await call("create_midi_clip", { trackId, start: 0, length: 64 });
    const { id: clipId } = clip.structuredContent?.["clip"] as { id: string };
    const notes = Array.from({ length: 64 }, (_, start) => ({ pitch: 40 + (start % 24), start, length: 1 }));
    expect((await call("add_notes", { clipId, notes })).isError ?? false).toBe(false);
  });

  afterAll(async () => {
    for (const close of closers) await close();
    await engine?.stop();
  });

  it("T-209 AC1 four analyses that take longer than one limit together all succeed, in order", async () => {
    // Before T-209 the fourth one failed: it needs four times this duration, and the limit is three times.
    const runMs = 3 * (await durationOf(await session({}), 16));
    const call = await session({ runMs });
    const finished: string[] = [];
    const began = performance.now();
    const analyses = [1, 2, 3, 4].map(async (number) => {
      const result = await analyze(call, 16);
      finished.push(`analysis ${number}`);
      return result;
    });
    const quick = call("get_transport").then((result) => {
      finished.push("quick");
      return result;
    });
    for (const result of await Promise.all([...analyses, quick])) {
      expect(result.isError ?? false, JSON.stringify(result)).toBe(false);
    }
    expect(performance.now() - began).toBeGreaterThan(runMs);
    expect(finished.filter((name) => name !== "quick")).toEqual([1, 2, 3, 4].map((number) => `analysis ${number}`));
    // The engine answers the quick command after the analysis that runs (T-213: during it), before those that wait.
    expect(finished.indexOf("quick")).toBeLessThan(finished.indexOf("analysis 2"));
  });

  it("T-209 an analysis that waited has the changes sent meanwhile, and says so", async () => {
    const call = await session({});
    const peak = (result: CallToolResult): number =>
      (result.structuredContent as { levels: { samplePeakDb: number } }).levels.samplePeakDb;
    const [before, after] = await Promise.all([
      analyze(call, 16),
      analyze(call, 16),
      call("set_volume_mixer", { trackId, volumeDb: -20 }),
    ]);
    expect(peak(after)).toBeLessThan(peak(before) - 10);
    expect(before.structuredContent).not.toHaveProperty("note");
    expect(after.structuredContent?.["note"]).toContain("set_volume_mixer");
  });

  it("T-209 AC2 a call that times out reports it, and the next one works without a restart", async () => {
    const measure = await session({});
    const [long, short] = [await durationOf(measure, 96, 1), await durationOf(measure, 1)];
    const runMs = long / 2;
    expect(short, "the short analysis has to fit into the limit easily").toBeLessThan(runMs / 2);
    const call = await session({ runMs });
    const slow = analyze(call, 96);
    const next = analyze(call, 1);
    expect(errorOf(await slow)).toMatchObject({ code: "engine_timeout" });
    const result = await next;
    expect(result.isError ?? false, JSON.stringify(result)).toBe(false);
  });
});

describe("T-209 the server process with calls in the queue", () => {
  const analysis = { name: "analyze_audio", arguments: { start: 0, end: 32 } };

  async function start(): Promise<{ server: RawMcpServer; enginePid: number }> {
    const server = startRawMcp(["--spawn-engine", engineBinary()]);
    await initializeRaw(server);
    return { server, enginePid: childPids(server.child.pid ?? -1)[0] ?? -1 };
  }

  it("T-209 AC3 progress goes over stdio only to the call that asked, and the server stops with calls in the queue", async () => {
    const { server, enginePid } = await start();
    try {
      const first = server.request("tools/call", analysis);
      const second = server.request("tools/call", { ...analysis, _meta: { progressToken: "two" } });
      await Promise.all([first, second]);
      const lines = server.stdoutLines.map((line) => JSON.parse(line) as { method?: string; params?: unknown });
      const progress = lines.filter(({ method }) => method === "notifications/progress").map(({ params }) => params);
      const [waiting, running] = progress;
      expect(waiting).toMatchObject({ progressToken: "two", progress: 1 });
      expect(JSON.stringify(waiting)).toContain("analyze_audio is waiting");
      expect(running).toMatchObject({ progressToken: "two", progress: 2 });
      expect(JSON.stringify(running)).toContain("analyze_audio is running");
      for (const params of progress) expect(params).toMatchObject({ progressToken: "two" });

      const exited = new Promise((done) => server.child.once("exit", done));
      for (let i = 0; i < 3; ++i) server.request("tools/call", analysis).catch(() => undefined);
      await new Promise((resolve) => setTimeout(resolve, 200)); // the first one runs
      server.child.stdin?.end();
      expect(await exited).toBe(0);
      await waitForExit(enginePid, 1_000);
    } finally {
      await server.close();
    }
  });

  it("T-209 an engine that crashes fails the waiting calls; they do not run on the new, empty project", async () => {
    const { server, enginePid } = await start();
    try {
      const calls = [1, 2, 3].map(() => server.request("tools/call", analysis));
      await new Promise((resolve) => setTimeout(resolve, 200));
      process.kill(enginePid, "SIGKILL");
      const errors = (await Promise.all(calls)).map((response) => errorOf(response["result"] as CallToolResult));
      expect(errors.map(({ code }) => code)).toEqual(["engine_exited", "engine_exited", "engine_exited"]);
      for (const { message } of errors.slice(1)) expect(message).toContain("was not sent");
      const again = (await server.request("tools/call", analysis))["result"] as CallToolResult;
      expect(again.isError ?? false, JSON.stringify(again)).toBe(false);
    } finally {
      await server.close();
    }
  });
});
