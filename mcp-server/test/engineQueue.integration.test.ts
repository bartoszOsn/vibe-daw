// T-209: parallel analyses with a real engine, which renders one at a time beside other commands (T-213).
import { mkdtempSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { createInterface } from "node:readline";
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
  const folder = mkdtempSync(join(tmpdir(), "vibe-t209-"));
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
    rmSync(folder, { recursive: true, force: true }); // not earlier: the engine creates audio/ of the open project again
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
    const quick = [call("get_transport"), call("set_volume_mixer", { trackId, volumeDb: 0 })].map(async (sent) => {
      const result = await sent;
      finished.push("quick");
      return result;
    });
    for (const result of await Promise.all([...analyses, ...quick])) {
      expect(result.isError ?? false, JSON.stringify(result)).toBe(false);
    }
    expect(performance.now() - began).toBeGreaterThan(runMs);
    // The quick commands are answered during the first analysis (T-213).
    expect(finished).toEqual(["quick", "quick", ...[1, 2, 3, 4].map((number) => `analysis ${number}`)]);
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

  it("T-209 an export that waits does not get the project that is opened after it", async () => {
    const call = await session({});
    const range = { format: "wav", start: 0, end: 16 };
    const songA = join(folder, "A.vibe");
    const songB = join(folder, "B.vibe");
    const ok = (result: CallToolResult): Record<string, unknown> => {
      expect(result.isError ?? false, JSON.stringify(result)).toBe(false);
      return result.structuredContent ?? {};
    };
    ok(await call("save_project", { path: songA }));
    ok(await call("new_project"));
    ok(await call("save_project", { path: songB }));
    ok(await call("open_project", { path: songA }));
    const results = await Promise.all([
      analyze(call, 16),
      call("export_audio", { ...range, path: join(folder, "song-A.wav") }),
      call("open_project", { path: songB }),
      call("get_project"),
      call("export_audio", { ...range, path: join(folder, "song-B.wav") }),
    ]);
    ok(await call("open_project", { path: songA })); // for the tests that follow
    const [, exportA, , project, exportB] = results.map(ok);
    expect(exportA?.["peakDb"]).toBeGreaterThan(-60);
    expect(exportB?.["peakDb"]).toBe(-200); // B is empty
    expect(project?.["tracks"], "what is read after the change is of the new project").toEqual([]);
  });

  it("T-209 a project can be opened while an export runs, which keeps its own project (T-213)", async () => {
    const call = await session({});
    const [songA, songB] = [join(folder, "running-A.vibe"), join(folder, "running-B.vibe")];
    for (const [name, args] of [
      ["save_project", { path: songA }],
      ["new_project", {}],
      ["save_project", { path: songB }],
      ["open_project", { path: songA }],
    ] as const) {
      expect((await call(name, args)).isError ?? false, name).toBe(false);
    }
    let ended = false;
    const exported = call("export_audio", { format: "wav", start: 0, end: 64, path: join(folder, "running.wav") });
    void exported.then(() => (ended = true));
    const [opened, project] = await Promise.all([call("open_project", { path: songB }), call("get_project")]);
    expect(ended, "the change and what follows it do not wait for the export").toBe(false);
    expect(opened.isError ?? false, JSON.stringify(opened)).toBe(false);
    expect(project.structuredContent?.["tracks"]).toEqual([]);
    expect((await exported).structuredContent?.["peakDb"]).toBeGreaterThan(-60);
    expect((await call("open_project", { path: songA })).isError ?? false).toBe(false); // for the tests that follow
  });

  it("T-209 a render that waits, then an import of its file: the import gets the new file", async () => {
    const call = await session({});
    const created = await call("create_track", { kind: "audio" });
    const { id: audioTrack } = created.structuredContent?.["track"] as { id: string };
    const path = join(folder, "bounce.wav");
    const results = await Promise.all([
      analyze(call, 16),
      call("render_project", { path, start: 0, end: 4 }),
      call("import_audio_clip", { trackId: audioTrack, filePath: path, start: 0 }),
    ]);
    for (const result of results) expect(result.isError ?? false, JSON.stringify(result)).toBe(false);
    expect((await call("undo_edit")).isError ?? false).toBe(false);
    expect((await call("delete_track", { trackId: audioTrack })).isError ?? false).toBe(false);
  });

  it("T-209 when a project cannot be opened, the calls sent after it do not run on the old one", async () => {
    const call = await session({});
    const [, opened, ...behind] = await Promise.all([
      analyze(call, 16),
      call("open_project", { path: join(folder, "missing.vibe") }),
      call("delete_track", { trackId }),
      call("export_audio", { format: "wav", start: 0, end: 1, path: join(folder, "missing.wav") }),
    ]);
    expect(opened.isError).toBe(true);
    for (const result of behind) expect(errorOf(result).code).toBe("not_sent");
    expect(JSON.stringify((await call("get_project")).structuredContent)).toContain(trackId);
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

  /** Sends three analyses and waits until the server has given the first one to the engine. */
  async function threeAnalyses(server: RawMcpServer): Promise<Promise<Record<string, unknown>>[]> {
    const { stdout } = server.child;
    if (!stdout) throw new Error("no server stdout");
    const running = new Promise<void>((done) => {
      createInterface({ input: stdout }).on("line", (line) => {
        if (line.includes('"progressToken":"first"') && line.includes("is running")) done();
      });
    });
    const calls = ["first", "second", "third"].map((progressToken) =>
      server.request("tools/call", { ...analysis, _meta: { progressToken } }),
    );
    await running;
    return calls;
  }

  it("T-209 AC3 progress goes over stdio only to the call that asked, and the server stops with calls in the queue", async () => {
    const { server, enginePid } = await start();
    try {
      const first = server.request("tools/call", analysis);
      const second = server.request("tools/call", { ...analysis, _meta: { progressToken: "two" } });
      await Promise.all([first, second]);
      const lines = server.stdoutLines.map((line) => JSON.parse(line) as { method?: string; params?: unknown });
      const progress = lines.filter(({ method }) => method === "notifications/progress").map(({ params }) => params);
      // On a slow machine each state is reported more than once (every 5 s).
      const states = progress.map((params) => /analyze_audio is (waiting|running)/.exec(JSON.stringify(params))?.[1]);
      expect(states.filter((state, index) => state !== states[index - 1])).toEqual(["waiting", "running"]);
      expect(progress).toEqual(
        progress.map((_, index) => expect.objectContaining({ progressToken: "two", progress: index + 1 }) as unknown),
      );

      const exited = new Promise((done) => server.child.once("exit", done));
      let answered = false;
      const calls = await threeAnalyses(server);
      calls[2]?.then(() => (answered = true)).catch(() => undefined);
      for (const call of calls) call.catch(() => undefined); // request() gives up later
      server.child.stdin?.end();
      expect(await exited).toBe(0);
      expect(answered, "the server has to stop while calls are in the queue").toBe(false);
      await waitForExit(enginePid, 1_000);
    } finally {
      await server.close();
    }
  });

  it("T-209 a client that cancels all its calls one by one does not change the project it wanted to leave", async () => {
    const { server, enginePid } = await start();
    const folder = mkdtempSync(join(tmpdir(), "vibe-t209-cancel-"));
    const call = async (name: string, args: Record<string, unknown> = {}): Promise<Record<string, unknown>> => {
      const result = (await server.request("tools/call", { name, arguments: args }))["result"] as CallToolResult;
      expect(result.isError ?? false, JSON.stringify(result)).toBe(false);
      return result.structuredContent ?? {};
    };
    try {
      const [songA, songB] = [join(folder, "A.vibe"), join(folder, "B.vibe")];
      await call("save_project", { path: songB });
      const { id: trackId } = (await call("create_track", { kind: "midi" }))["track"] as { id: string };
      await call("save_project", { path: songA });

      // The engine stands still, so the project change waits for the second analysis until all are cancelled.
      process.kill(enginePid, "SIGSTOP");
      const requests: [string, Record<string, unknown>][] = [
        ["analyze_audio", { start: 0, end: 1 }],
        ["analyze_audio", { start: 0, end: 1 }],
        ["open_project", { path: songB }],
        ["delete_track", { trackId }],
        ["save_project", {}],
      ];
      const ids = requests.map(([name, args]) => {
        server.request("tools/call", { name, arguments: args }).catch(() => undefined); // may never be answered
        return server.lastId();
      });
      // Each cancellation is read on its own, after the calls: the server answers this one without the engine.
      const allRead = (): Promise<unknown> => call("describe_tool", { type: "Clip" });
      await allRead();
      for (const requestId of ids) {
        server.notify("notifications/cancelled", { requestId });
        await allRead();
      }
      process.kill(enginePid, "SIGCONT");

      expect(JSON.stringify((await call("get_project"))["tracks"])).toContain(trackId);
      await call("open_project", { path: songA });
      const saved = JSON.stringify((await call("get_project"))["tracks"]);
      expect(saved, "project A was saved by a cancelled call").toContain(trackId);
    } finally {
      process.kill(enginePid, "SIGCONT");
      await server.close();
      rmSync(folder, { recursive: true, force: true });
    }
  });

  it("T-209 an engine that crashes fails the waiting calls; they do not run on the new, empty project", async () => {
    const { server, enginePid } = await start();
    try {
      // The connection is open, and the engine stands still: it cannot answer before it is killed, however fast it is.
      await server.request("tools/call", { name: "get_transport", arguments: {} });
      process.kill(enginePid, "SIGSTOP");
      const calls = await threeAnalyses(server);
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
