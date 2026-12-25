// Process-level tests of `dist/main.js --spawn-engine`: stdout hygiene, engine lifetime and engine crashes.
// The server runs as a raw child process (no SDK client) so stdout can be checked line by line and the
// server can be killed. Uses pgrep to find the spawned engine (Linux/macOS).
import { readdirSync, readFileSync } from "node:fs";
import { dirname, join } from "node:path";
import { describe, expect, it } from "vitest";
import {
  childPids,
  engineBinary,
  initializeRaw,
  isAlive,
  startRawMcp,
  waitForExit,
  type RawMcpServer,
} from "./helpers.js";

interface ToolCallResult {
  isError?: boolean;
  content: { type: string; text: string }[];
  structuredContent?: Record<string, unknown>;
}

async function callTool(
  server: RawMcpServer,
  name: string,
  args: Record<string, unknown> = {},
): Promise<ToolCallResult> {
  const response = await server.request("tools/call", { name, arguments: args });
  if (!("result" in response)) throw new Error(`tools/call ${name} failed: ${JSON.stringify(response)}`);
  return response["result"] as ToolCallResult;
}

/**
 * waitForExit returns once the engine is a zombie, possibly before the server's Node runtime has reaped it
 * and handled its "exit" event. Wait a little longer so the next call takes the restart path.
 */
function letServerNoticeExit(): Promise<void> {
  return new Promise((resolveDelay) => setTimeout(resolveDelay, 300));
}

function delay(ms: number): Promise<void> {
  return new Promise((resolveDelay) => setTimeout(resolveDelay, ms));
}

function enginePidOf(server: RawMcpServer): number {
  const serverPid = server.child.pid;
  if (serverPid === undefined) throw new Error("MCP server has no pid");
  const pids = childPids(serverPid);
  expect(pids, "the MCP server should have exactly one child (the engine)").toHaveLength(1);
  return pids[0] ?? -1;
}

describe("MCP server process with --spawn-engine", () => {
  it("T-010 every stdout line is a JSON-RPC 2.0 message during a session that spawns the engine", async () => {
    const server = startRawMcp(["--spawn-engine", engineBinary()]);
    const enginePid = await initializeRaw(server)
      .then(() => enginePidOf(server))
      .catch(async (error: unknown) => {
        await server.close();
        throw error;
      });
    try {
      const list = await server.request("tools/list");
      expect(list).toHaveProperty("result.tools");
      expect((await callTool(server, "create_track", { kind: "midi" })).isError ?? false).toBe(false);
      expect((await callTool(server, "list_tracks")).isError ?? false).toBe(false);
      expect((await callTool(server, "rename_track", { trackId: "nope", name: "x" })).isError).toBe(true);
      const unknown = await server.request("tools/call", { name: "no_such_tool", arguments: {} });
      expect(unknown).toHaveProperty("error.code", -32602);
    } finally {
      await server.close();
    }
    // The engine stops with the server (stdin EOF path).
    await waitForExit(enginePid, 5_000);

    expect(server.stdoutLines.length).toBeGreaterThanOrEqual(6);
    for (const line of server.stdoutLines) {
      let message: unknown;
      try {
        message = JSON.parse(line);
      } catch {
        expect.fail(`stdout line is not JSON: ${line}`);
      }
      expect(message, line).toMatchObject({ jsonrpc: "2.0" });
      const m = message as Record<string, unknown>;
      expect("id" in m || "method" in m, line).toBe(true);
    }
  });

  it("T-010 the spawned engine exits within 3 s when the MCP server is killed with SIGKILL", async () => {
    const server = startRawMcp(["--spawn-engine", engineBinary()]);
    try {
      await initializeRaw(server);
      const enginePid = enginePidOf(server);
      server.child.kill("SIGKILL");
      const tookMs = await waitForExit(enginePid, 3_000);
      expect(tookMs).toBeLessThan(3_000);
    } finally {
      await server.close();
    }
  });

  it("T-010 an engine crash is reported as engine_exited, then a new engine serves the next call", async () => {
    const server = startRawMcp(["--spawn-engine", engineBinary()]);
    try {
      await initializeRaw(server);
      expect((await callTool(server, "create_track", { kind: "midi" })).isError ?? false).toBe(false);
      const crashedPid = enginePidOf(server);
      process.kill(crashedPid, "SIGKILL");
      await waitForExit(crashedPid, 5_000);
      await letServerNoticeExit();

      const failed = await callTool(server, "get_project");
      expect(failed.isError).toBe(true);
      const { error } = JSON.parse(failed.content[0]?.text ?? "{}") as {
        error: { code: string; message: string; data: { exitCode: number | null; signal: string | null } };
      };
      expect(error.code).toBe("engine_exited");
      expect(error.data).toEqual({ exitCode: null, signal: "SIGKILL" });
      expect(error.message).toContain("signal SIGKILL");
      expect(error.message).toContain("A new engine");

      const recovered = await callTool(server, "get_project");
      expect(recovered.isError ?? false).toBe(false);
      expect(recovered.structuredContent).toMatchObject({ tracks: [] });
      const newPid = enginePidOf(server);
      expect(newPid).not.toBe(crashedPid);
    } finally {
      await server.close();
    }
  });
  it("T-010 concurrent tool calls after an engine crash start exactly one new engine", async () => {
    const server = startRawMcp(["--spawn-engine", engineBinary()]);
    try {
      await initializeRaw(server);
      const crashedPid = enginePidOf(server);
      process.kill(crashedPid, "SIGKILL");
      await waitForExit(crashedPid, 5_000);
      await letServerNoticeExit();

      const results = await Promise.all([callTool(server, "get_project"), callTool(server, "list_tracks")]);
      for (const result of results) {
        if (result.isError) expect(result.content[0]?.text).toContain("engine_exited");
      }
      const newPid = enginePidOf(server);
      expect(newPid).not.toBe(crashedPid);

      const recovered = await callTool(server, "get_project");
      expect(recovered.isError ?? false).toBe(false);
      expect(enginePidOf(server)).toBe(newPid);
    } finally {
      await server.close();
    }
  });

  // The engine is stopped (SIGSTOP) while the server shuts down, as on a machine too busy to run it. Before T-191 the
  // server then exited first, and the engine wrote into a HOME that its owner was already removing (ENOTEMPTY).
  it.each(["stdin EOF", "SIGTERM"] as const)(
    "T-191 AC1 after %s the server exits only when its engine has shut down cleanly",
    async (request) => {
      const server = startRawMcp(["--spawn-engine", engineBinary()]);
      try {
        await initializeRaw(server);
        expect((await callTool(server, "create_track", { kind: "midi" })).isError ?? false).toBe(false);
        const enginePid = enginePidOf(server);
        let engineAliveAtExit: boolean | undefined;
        const exited = new Promise<number | null>((done) => {
          server.child.once("exit", (code) => {
            engineAliveAtExit = isAlive(enginePid);
            done(code);
          });
        });

        process.kill(enginePid, "SIGSTOP");
        try {
          if (request === "SIGTERM") server.child.kill("SIGTERM");
          else server.child.stdin?.end();
          await delay(700);
          expect(engineAliveAtExit, "the server exited while its engine was still running").toBeUndefined();
        } finally {
          process.kill(enginePid, "SIGCONT");
        }
        expect(await exited).toBe(0);
        expect(engineAliveAtExit).toBe(false);
        // A clean shutdown, not a kill: the unsaved track is in a last recovery copy.
        const files = readdirSync(server.home, { recursive: true, encoding: "utf8" });
        expect(files.filter((file) => file.endsWith("recovery.json"))).toHaveLength(1);
      } finally {
        await server.close();
      }
    },
  );

  it("T-191 AC1 an engine that does not react is killed, so it does not outlive the server", async () => {
    const server = startRawMcp(["--spawn-engine", engineBinary()]);
    try {
      await initializeRaw(server);
      const enginePid = enginePidOf(server);
      process.kill(enginePid, "SIGSTOP"); // and never continued
      const exited = new Promise<number | null>((done) => server.child.once("exit", done));
      server.child.stdin?.end();
      expect(await exited).toBe(0);
      await waitForExit(enginePid, 1_000);
    } finally {
      await server.close({ engineKilled: true });
    }
  });

  it("T-210 the raw test helper fails when the server had to kill the engine", async () => {
    const server = startRawMcp(["--spawn-engine", engineBinary()]);
    await initializeRaw(server);
    process.kill(enginePidOf(server), "SIGSTOP"); // and never continued
    await expect(server.close()).rejects.toThrow("the server had to kill it");
  });

  // What closing a terminal does. The shell and the system may both send the signal, so a second one must do no harm.
  it.each([1, 2])(
    "T-210 AC2 SIGHUP to the process group of server and engine (%i times) leaves one recovery copy with the last change",
    async (times) => {
      const server = startRawMcp(["--spawn-engine", engineBinary()], { ownProcessGroup: true });
      try {
        await initializeRaw(server);
        expect((await callTool(server, "create_track", { kind: "midi", name: "First" })).isError ?? false).toBe(false);
        expect((await callTool(server, "create_track", { kind: "midi", name: "Last" })).isError ?? false).toBe(false);
        const enginePid = enginePidOf(server);
        const group = server.child.pid;
        if (group === undefined) throw new Error("MCP server has no pid");
        const exited = new Promise<number | null>((done) => server.child.once("exit", done));

        // Two signals sent at once can merge into one, so the second one waits until the first was handled.
        for (let i = 0; i < times; ++i) {
          process.kill(-group, "SIGHUP");
          await delay(5);
        }
        expect(await exited).toBe(0);
        await waitForExit(enginePid, 1_000);

        const files = readdirSync(server.home, { recursive: true, encoding: "utf8" });
        const copies = files.filter((file) => file.endsWith("recovery.json"));
        expect(copies).toHaveLength(1);
        const entry = join(server.home, dirname(copies[0] ?? ""));
        expect(JSON.parse(readFileSync(join(entry, "recovery.json"), "utf8"))).toMatchObject({ trackCount: 2 });
        const contents = readdirSync(entry, { recursive: true, withFileTypes: true })
          .filter((file) => file.isFile())
          .map((file) => readFileSync(join(file.parentPath, file.name), "utf8"));
        expect(contents.join("\n")).toContain('name="Last"');
      } finally {
        await server.close();
      }
    },
  );
});
