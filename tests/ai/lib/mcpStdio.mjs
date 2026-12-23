// T-037: minimal MCP stdio client without dependencies, used by tests/ai/mcp-call.mjs and tests/ai/check.mjs.
//
// Starts the Vibe DAW MCP server (`node mcp-server/dist/main.js`) as a child process and speaks MCP
// (newline-delimited JSON-RPC 2.0) with it: initialize, tools/list, tools/call. The server connects to the
// engine given by `engineUrl` (VIBE_ENGINE_URL), so every call goes through the same path as a real MCP
// client (Claude Code): MCP server -> engine WebSocket -> command layer.
import { spawn, spawnSync } from "node:child_process";
import { existsSync, readdirSync, statSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { createInterface } from "node:readline";
import { fileURLToPath } from "node:url";

export const repoRoot = resolve(dirname(fileURLToPath(import.meta.url)), "..", "..", "..");
export const serverEntry = join(repoRoot, "mcp-server", "dist", "main.js");
export const DEFAULT_ENGINE_URL = "ws://127.0.0.1:7653";

const PROTOCOL_VERSION = "2025-06-18";
const REQUEST_TIMEOUT_MS = 120_000;

/** Newest modification time (ms) of the files under `dir`, skipping node_modules, generated output and caches. */
function newestMtime(dir) {
  let newest = 0;
  for (const entry of readdirSync(dir, { withFileTypes: true })) {
    if (["node_modules", "generated", "__pycache__", "dist"].includes(entry.name)) continue;
    const path = join(dir, entry.name);
    newest = Math.max(newest, entry.isDirectory() ? newestMtime(path) : statSync(path).mtimeMs);
  }
  return newest;
}

/** True if mcp-server/dist/main.js is missing or older than the MCP server or schema sources it bundles. */
function serverBundleStale() {
  if (!existsSync(serverEntry)) return true;
  const built = statSync(serverEntry).mtimeMs;
  return [join(repoRoot, "mcp-server", "src"), join(repoRoot, "schema")].some(
    (dir) => existsSync(dir) && newestMtime(dir) > built,
  );
}

/**
 * Builds mcp-server/dist/main.js if it is missing or older than its sources, so a stale bundle from an older
 * checkout never serves outdated tools (needs `pnpm install` in the repo).
 */
export function ensureServerBuilt() {
  if (!serverBundleStale()) return;
  process.stderr.write(`[vibe-ai] building ${serverEntry} ...\n`);
  const result = spawnSync(process.execPath, ["build.mjs"], {
    cwd: join(repoRoot, "mcp-server"),
    stdio: ["ignore", "inherit", "inherit"],
  });
  if (result.status !== 0 || !existsSync(serverEntry))
    throw new Error(
      `cannot build the MCP server (exit ${result.status}). Run "pnpm install" and ` +
        `"pnpm --filter @vibe-daw/mcp-server build" in ${repoRoot}.`,
    );
}

/** Engine URL: explicit value, else $VIBE_ENGINE_URL, else the engine's default port. */
export function resolveEngineUrl(explicit) {
  return explicit ?? process.env.VIBE_ENGINE_URL ?? DEFAULT_ENGINE_URL;
}

export class McpStdioClient {
  /** @param {{ engineUrl: string, readOnly?: boolean, verbose?: boolean }} options */
  constructor(options) {
    this.options = options;
    this.nextId = 1;
    this.pending = new Map();
    this.stderr = [];
  }

  async connect() {
    ensureServerBuilt();
    const args = [serverEntry, "--engine-url", this.options.engineUrl];
    if (this.options.readOnly) args.push("--read-only");
    this.child = spawn(process.execPath, args, {
      stdio: ["pipe", "pipe", "pipe"],
    });
    this.child.stderr.on("data", (chunk) => {
      const text = chunk.toString();
      this.stderr.push(text);
      if (this.options.verbose) process.stderr.write(text);
    });
    this.exited = new Promise((done) => this.child.once("exit", (code, signal) => done({ code, signal })));
    this.exited.then(({ code, signal }) => {
      for (const { reject, timer } of this.pending.values()) {
        // Without clearTimeout the pending timers would keep this process alive for up to REQUEST_TIMEOUT_MS.
        clearTimeout(timer);
        reject(new Error(`MCP server exited (code ${code}, signal ${signal}):\n${this.stderr.join("")}`));
      }
      this.pending.clear();
    });
    createInterface({ input: this.child.stdout }).on("line", (line) => {
      let message;
      try {
        message = JSON.parse(line);
      } catch {
        return; // stdout belongs to MCP; anything else is a server bug, ignored here
      }
      if (typeof message.id !== "number") return; // notifications
      const waiter = this.pending.get(message.id);
      if (!waiter) return;
      this.pending.delete(message.id);
      clearTimeout(waiter.timer);
      if (message.error) {
        const error = new Error(`${message.error.message} (JSON-RPC ${message.error.code})`);
        error.rpcError = message.error;
        waiter.reject(error);
      } else waiter.resolve(message.result);
    });
    await this.request("initialize", {
      protocolVersion: PROTOCOL_VERSION,
      capabilities: {},
      clientInfo: { name: "vibe-daw-ai-bridge", version: "0.1.0" },
    });
    this.send({ method: "notifications/initialized" });
  }

  send(message) {
    this.child.stdin.write(`${JSON.stringify({ jsonrpc: "2.0", ...message })}\n`);
  }

  request(method, params) {
    return new Promise((resolveResult, reject) => {
      const id = this.nextId++;
      const timer = setTimeout(() => {
        this.pending.delete(id);
        reject(new Error(`no answer to ${method} within ${REQUEST_TIMEOUT_MS} ms`));
      }, REQUEST_TIMEOUT_MS);
      this.pending.set(id, { resolve: resolveResult, reject, timer });
      this.send({ id, method, ...(params === undefined ? {} : { params }) });
    });
  }

  /** All tools (follows pagination). */
  async listTools() {
    const tools = [];
    let cursor;
    do {
      const page = await this.request("tools/list", cursor === undefined ? {} : { cursor });
      tools.push(...page.tools);
      cursor = page.nextCursor;
    } while (cursor !== undefined);
    return tools;
  }

  /**
   * Calls a tool. Returns { isError, value }: value = structuredContent, else the text content parsed as
   * JSON, else the raw text.
   */
  async callTool(name, args = {}) {
    const result = await this.request("tools/call", { name, arguments: args });
    const text = (result.content ?? [])
      .filter((item) => item.type === "text")
      .map((item) => item.text)
      .join("\n");
    let value = result.structuredContent;
    if (value === undefined) {
      try {
        value = JSON.parse(text);
      } catch {
        value = text;
      }
    }
    return { isError: result.isError === true, value };
  }

  /** Calls a tool and throws when it reports an error. */
  async callToolOrThrow(name, args = {}) {
    const { isError, value } = await this.callTool(name, args);
    if (isError) throw new Error(`${name} failed: ${JSON.stringify(value)}`);
    return value;
  }

  async close() {
    if (!this.child || this.child.exitCode !== null || this.child.signalCode !== null) return;
    this.child.stdin.end();
    const killer = setTimeout(() => this.child.kill("SIGKILL"), 5_000);
    await this.exited;
    clearTimeout(killer);
  }
}

/**
 * Reads the whole engine state for a checker: { project, notes: { <midi clip id>: notes[] },
 * parameters: { <device id>: parameters[] } } (devices of every track and of the master; T-058).
 */
export async function readProjectState(client) {
  const project = await client.callToolOrThrow("get_project");
  const notes = {};
  const parameters = {};
  const devices = [...(project.master?.devices ?? [])];
  for (const track of project.tracks ?? []) {
    devices.push(...(track.devices ?? []));
    for (const clip of track.clips ?? [])
      if (clip.kind === "midi")
        notes[clip.id] = (await client.callToolOrThrow("list_notes", { clipId: clip.id })).notes;
  }
  for (const device of devices)
    parameters[device.id] = (
      await client.callToolOrThrow("list_parameters_device", { deviceId: device.id })
    ).parameters;
  return { project, notes, parameters };
}
