// Test helpers: start a headless engine and the MCP server (dist/main.js) with an MCP client.
import { spawn, spawnSync, type ChildProcess } from "node:child_process";
import { existsSync, mkdtempSync, readFileSync, rmSync } from "node:fs";
import { createServer } from "node:net";
import { tmpdir } from "node:os";
import { dirname, join, resolve } from "node:path";
import { createInterface } from "node:readline";
import { fileURLToPath } from "node:url";
import { Client } from "@modelcontextprotocol/sdk/client/index.js";
import { StdioClientTransport } from "@modelcontextprotocol/sdk/client/stdio.js";
import { AjvJsonSchemaValidator } from "@modelcontextprotocol/sdk/validation/ajv";
import type { JsonSchemaType } from "@modelcontextprotocol/sdk/validation/types.js";
import { ENGINE_KILLED_LOG } from "../src/spawnedEngine.js";
import { buildTools } from "../src/tools.js";

export const mcpServerDir = resolve(dirname(fileURLToPath(import.meta.url)), "..");
export const repoRoot = resolve(mcpServerDir, "..");
export const serverEntry = join(mcpServerDir, "dist", "main.js");

/** Path of the vibe-engine binary: $VIBE_ENGINE_BIN or build/linux-debug/bin/vibe-engine. Throws if missing. */
export function engineBinary(): string {
  const fromEnv = process.env["VIBE_ENGINE_BIN"];
  const path = fromEnv ? resolve(fromEnv) : join(repoRoot, "build", "linux-debug", "bin", "vibe-engine");
  if (!existsSync(path)) {
    throw new Error(
      `vibe-engine not found at ${path}. Build the engine first (cmake --preset linux-debug && ` +
        "cmake --build --preset linux-debug) or set VIBE_ENGINE_BIN to the binary.",
    );
  }
  return path;
}

/** A fresh HOME/config dir per process so tests never share settings files (ADR-019). */
export function isolatedEnv(home: string): Record<string, string> {
  const env: Record<string, string> = {};
  for (const [key, value] of Object.entries(process.env))
    if (value !== undefined && key !== "DISPLAY") env[key] = value;
  env["HOME"] = home;
  env["XDG_CONFIG_HOME"] = join(home, ".config");
  env["APPDATA"] = join(home, "AppData");
  // T-018: temp files of the spawned processes stay inside `home` too.
  for (const name of ["TMPDIR", "TMP", "TEMP"]) env[name] = home;
  return env;
}

export interface RunningEngine {
  url: string;
  stop(): Promise<void>;
}

/** Starts `vibe-engine --headless --port 0` with `extraArgs` (e.g. `--test-devices`, T-070) in a fresh HOME. */
export async function startEngine(extraArgs: readonly string[] = []): Promise<RunningEngine> {
  const home = mkdtempSync(join(tmpdir(), "vibe-mcp-test-"));
  const child: ChildProcess = spawn(engineBinary(), ["--headless", "--port", "0", ...extraArgs], {
    env: isolatedEnv(home),
    stdio: ["ignore", "pipe", "inherit"],
  });
  const output: string[] = [];
  const port = await new Promise<string>((resolvePort, reject) => {
    const timer = setTimeout(() => {
      reject(new Error(`engine did not print VIBE_RPC_PORT in time:\n${output.join("\n")}`));
    }, 60_000);
    child.on("exit", (code) => {
      clearTimeout(timer);
      reject(new Error(`engine exited (code ${code}) before listening:\n${output.join("\n")}`));
    });
    if (!child.stdout) throw new Error("no engine stdout");
    createInterface({ input: child.stdout }).on("line", (line) => {
      output.push(line);
      const match = /^VIBE_RPC_PORT=(\d+)/.exec(line);
      if (match?.[1]) {
        clearTimeout(timer);
        resolvePort(match[1]);
      }
    });
  });
  return {
    url: `ws://127.0.0.1:${port}`,
    stop: () =>
      stopProcess(child).finally(() => {
        rmSync(home, { recursive: true, force: true });
      }),
  };
}

function stopProcess(child: ChildProcess): Promise<void> {
  if (child.exitCode !== null || child.signalCode !== null) return Promise.resolve();
  return new Promise((done) => {
    const killer = setTimeout(() => child.kill("SIGKILL"), 15_000);
    child.once("exit", () => {
      clearTimeout(killer);
      done();
    });
    child.kill("SIGTERM");
  });
}

export interface McpSession {
  client: Client;
  close(): Promise<void>;
}

/** Starts dist/main.js over stdio (args/env as given) and connects an MCP client to it. */
export async function startMcp(options: { args?: string[]; env?: Record<string, string> } = {}): Promise<McpSession> {
  const home = mkdtempSync(join(tmpdir(), "vibe-mcp-home-"));
  const transport = new StdioClientTransport({
    command: process.execPath,
    args: [serverEntry, ...(options.args ?? [])],
    env: { ...isolatedEnv(home), ...options.env },
    stderr: "inherit",
  });
  const client = new Client({ name: "vibe-daw-mcp-tests", version: "0.0.0" });
  await client.connect(transport);
  checkResultSchemas(client);
  return {
    client,
    close: async () => {
      const engines = spawnedEngines(transport.pid);
      await client.close();
      await enginesGone(engines);
      rmSync(home, { recursive: true, force: true });
    },
  };
}

const validators = new AjvJsonSchemaValidator();
const resultValidators = new Map(
  buildTools().flatMap((tool) =>
    tool.outputSchema ? [[tool.name, validators.getValidator(tool.outputSchema as JsonSchemaType)] as const] : [],
  ),
);

/**
 * Checks every structured result against the command's result schema. The SDK client did this by itself while the
 * tool list had output schemas (T-192).
 */
function checkResultSchemas(client: Client): void {
  const callTool = client.callTool.bind(client);
  client.callTool = async (...args) => {
    const result = await callTool(...args);
    const validate = resultValidators.get(args[0].name);
    if (validate && result.isError !== true) {
      const { valid, errorMessage } = validate(result.structuredContent);
      if (!valid) throw new Error(`result of ${args[0].name} does not match its schema: ${errorMessage}`);
    }
    return result;
  };
}

/** The engine a running MCP server started (--spawn-engine), as a list of pids. Empty on Windows, without pgrep. */
function spawnedEngines(serverPid: number | null | undefined): number[] {
  return serverPid == null || process.platform === "win32" ? [] : childPids(serverPid);
}

/**
 * Waits until these engines have exited. The server stops its engine before it exits, but a client may kill a slow
 * server (the SDK does after 4 s), and the engine then ends on its own. It writes its settings and a recovery copy
 * into HOME while it shuts down, so HOME may only be removed afterwards (T-191). An engine that keeps running is an
 * error, never something to clean up around.
 */
async function enginesGone(pids: number[]): Promise<void> {
  for (const pid of pids) await waitForExit(pid, 15_000);
}

/** A loopback TCP port that was free a moment ago and has nothing listening (bind, read port, close). */
export function closedPort(): Promise<number> {
  return new Promise((resolvePort, reject) => {
    const server = createServer();
    server.once("error", reject);
    server.listen(0, "127.0.0.1", () => {
      const address = server.address();
      if (address === null || typeof address === "string") {
        reject(new Error("no TCP address"));
        return;
      }
      server.close(() => {
        resolvePort(address.port);
      });
    });
  });
}

/** True while a process with this pid exists and is not a zombie (an exited but unreaped process). */
export function isAlive(pid: number): boolean {
  try {
    process.kill(pid, 0);
  } catch {
    return false;
  }
  return !isZombie(pid);
}

/** State "Z" in /proc/<pid>/stat (Linux) or `ps -o stat=` (macOS). */
function isZombie(pid: number): boolean {
  try {
    const stat = readFileSync(`/proc/${pid}/stat`, "utf8");
    // Format: "<pid> (<comm>) <state> ..."; comm may contain spaces/parentheses, so split after the last ")".
    return stat
      .slice(stat.lastIndexOf(")") + 1)
      .trim()
      .startsWith("Z");
  } catch {
    // No /proc (macOS) or the process vanished: fall back to ps.
  }
  const result = spawnSync("ps", ["-o", "stat=", "-p", String(pid)], { encoding: "utf8" });
  if (result.error) return false;
  const state = result.stdout.trim();
  // Empty output = the process is gone by now.
  return state.length === 0 || state.startsWith("Z");
}

/** Polls until the process is gone; resolves with the time it took (ms) or rejects after timeoutMs. */
export async function waitForExit(pid: number, timeoutMs: number): Promise<number> {
  const start = Date.now();
  while (isAlive(pid)) {
    if (Date.now() - start > timeoutMs) throw new Error(`process ${pid} still alive after ${timeoutMs} ms`);
    await new Promise((resolveDelay) => setTimeout(resolveDelay, 50));
  }
  return Date.now() - start;
}

/** Pids of the direct children of a process (Linux/macOS, via pgrep). */
export function childPids(pid: number): number[] {
  const result = spawnSync("pgrep", ["-P", String(pid)], { encoding: "utf8" });
  if (result.error) {
    throw new Error(
      `cannot run pgrep (${result.error.message}); these tests need it to find the spawned engine. ` +
        "Install procps (Debian/Ubuntu: apt-get install procps).",
    );
  }
  // pgrep exits 1 when nothing matches; anything above that is a real failure.
  if (result.status !== null && result.status > 1)
    throw new Error(`pgrep -P ${pid} failed (exit ${result.status}): ${result.stderr}`);
  return result.stdout
    .split("\n")
    .filter((line) => line.trim().length > 0)
    .map(Number);
}

/**
 * The MCP server as a raw child process speaking newline-delimited JSON-RPC on stdio, for tests that
 * inspect stdout byte-for-byte or kill the server. Every stdout line is kept in `stdoutLines`.
 */
export interface RawMcpServer {
  child: ChildProcess;
  /** HOME of the server and its engine; close() removes it. */
  home: string;
  stdoutLines: string[];
  /** Sends a request and resolves with the response object (matched by id). */
  request(method: string, params?: unknown): Promise<Record<string, unknown>>;
  /** The id of the last request, e.g. to cancel it. */
  lastId(): number;
  notify(method: string, params?: unknown): void;
  /**
   * Ends stdin and waits for the server and its engine to exit. Fails if the engine did not stop by itself and the
   * server had to kill it (T-210), unless the test is about that.
   */
  close(options?: { engineKilled?: boolean }): Promise<void>;
}

/** `ownProcessGroup`: server and engine form a process group of their own (id: the server's pid), like in a terminal. */
export function startRawMcp(args: string[], options: { ownProcessGroup?: boolean } = {}): RawMcpServer {
  const home = mkdtempSync(join(tmpdir(), "vibe-mcp-raw-"));
  const child = spawn(process.execPath, [serverEntry, ...args], {
    env: isolatedEnv(home),
    stdio: ["pipe", "pipe", "pipe"],
    detached: options.ownProcessGroup === true,
  });
  let log = "";
  child.stderr.setEncoding("utf8").on("data", (chunk: string) => {
    process.stderr.write(chunk);
    log += chunk;
  });
  // "close", not "exit": then all of stderr has arrived.
  const closed = new Promise<void>((done) => {
    child.once("close", () => {
      done();
    });
  });
  const stdoutLines: string[] = [];
  const waiting = new Map<number, (response: Record<string, unknown>) => void>();
  let nextId = 1;
  const stdin = child.stdin;
  createInterface({ input: child.stdout }).on("line", (line) => {
    stdoutLines.push(line);
    try {
      const message = JSON.parse(line) as Record<string, unknown>;
      if (typeof message["id"] === "number") waiting.get(message["id"])?.(message);
    } catch {
      // Recorded in stdoutLines; the test asserts on it.
    }
  });
  const send = (message: Record<string, unknown>): void => {
    stdin.write(`${JSON.stringify({ jsonrpc: "2.0", ...message })}\n`);
  };
  return {
    child,
    home,
    stdoutLines,
    request: (method, params) =>
      new Promise((resolveResponse, reject) => {
        const id = nextId++;
        const timer = setTimeout(() => {
          reject(new Error(`no response to ${method}`));
        }, 60_000);
        waiting.set(id, (response) => {
          clearTimeout(timer);
          resolveResponse(response);
        });
        send({ id, method, ...(params === undefined ? {} : { params }) });
      }),
    lastId: () => nextId - 1,
    notify: (method, params) => {
      send({ method, ...(params === undefined ? {} : { params }) });
    },
    close: async ({ engineKilled = false } = {}) => {
      const engines = child.exitCode === null && child.signalCode === null ? spawnedEngines(child.pid) : [];
      stdin.end();
      await closed;
      await enginesGone(engines);
      rmSync(home, { recursive: true, force: true });
      if (log.includes(ENGINE_KILLED_LOG) !== engineKilled) {
        throw new Error(
          engineKilled ? "the server did not have to kill its engine" : "the engine hung: the server had to kill it",
        );
      }
    },
  };
}

/** initialize + notifications/initialized. */
export async function initializeRaw(server: RawMcpServer): Promise<void> {
  const response = await server.request("initialize", {
    protocolVersion: "2025-06-18",
    capabilities: {},
    clientInfo: { name: "vibe-daw-raw-test", version: "0.0.0" },
  });
  if (!("result" in response)) throw new Error(`initialize failed: ${JSON.stringify(response)}`);
  server.notify("notifications/initialized");
}
