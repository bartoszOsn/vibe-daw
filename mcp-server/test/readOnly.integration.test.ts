// T-024: `--read-only` MCP server (read access to the engine, only non-mutating tools) and the engine-side
// refusal of mutating commands on read connections.
import { readdirSync, readFileSync } from "node:fs";
import type { AddressInfo } from "node:net";
import { join } from "node:path";
import { ErrorCode, McpError, type CallToolResult } from "@modelcontextprotocol/sdk/types.js";
import { commandRegistry } from "@vibe-daw/schema";
import { afterAll, beforeAll, describe, expect, it } from "vitest";
import WebSocket, { WebSocketServer } from "ws";
import { EngineClient, EngineRpcError, engineUrlForAccess } from "../src/engineClient.js";
import { buildTools, toolNameForCommand } from "../src/tools.js";
import { engineBinary, repoRoot, startEngine, startMcp, type McpSession, type RunningEngine } from "./helpers.js";

interface SchemaCommand {
  name: string;
  mcp: boolean;
  mutates: boolean;
}

/** Commands read directly from the schema files (independent of the generated registry). */
function schemaCommands(): SchemaCommand[] {
  const dir = join(repoRoot, "schema", "commands");
  return readdirSync(dir)
    .filter((file) => file.endsWith(".json"))
    .map((file) => JSON.parse(readFileSync(join(dir, file), "utf8")) as SchemaCommand);
}

function readOnlyToolNames(): string[] {
  return schemaCommands()
    .filter((command) => command.mcp && !command.mutates)
    .map((command) => toolNameForCommand(command.name))
    .sort();
}

function textOf(result: CallToolResult): string {
  const first = result.content[0];
  if (first?.type !== "text") throw new Error(`expected text content, got ${JSON.stringify(result.content)}`);
  return first.text;
}

async function call(session: McpSession, name: string, args: Record<string, unknown> = {}): Promise<unknown> {
  const result = (await session.client.callTool({ name, arguments: args })) as CallToolResult;
  expect(result.isError ?? false, textOf(result)).toBe(false);
  return JSON.parse(textOf(result));
}

function rawText(data: WebSocket.RawData): string {
  if (Buffer.isBuffer(data)) return data.toString("utf8");
  if (Array.isArray(data)) return Buffer.concat(data).toString("utf8");
  return Buffer.from(data).toString("utf8");
}

/** Sends one raw JSON-RPC request over a new WebSocket and resolves with the response object. */
function rawRequest(url: string, request: Record<string, unknown>): Promise<Record<string, unknown>> {
  return new Promise((resolve, reject) => {
    const socket = new WebSocket(url);
    const timer = setTimeout(() => {
      socket.terminate();
      reject(new Error(`no response from ${url}`));
    }, 30_000);
    socket.on("open", () => {
      socket.send(JSON.stringify(request));
    });
    socket.on("message", (data: WebSocket.RawData) => {
      const message = JSON.parse(rawText(data)) as Record<string, unknown>;
      if (message["id"] !== request["id"]) return; // notifications
      clearTimeout(timer);
      socket.close();
      resolve(message);
    });
    socket.on("error", (error) => {
      clearTimeout(timer);
      reject(error);
    });
  });
}

describe("read-only tool list and URL (unit)", () => {
  it("T-024 AC2 buildTools({readOnly}) keeps only mutates:false commands", () => {
    const tools = buildTools(undefined, { readOnly: true });
    expect(tools.map((tool) => tool.name).sort()).toEqual(readOnlyToolNames());
    expect(tools.length).toBeGreaterThan(0);
    for (const tool of tools) {
      expect(commandRegistry[tool.command as keyof typeof commandRegistry].mutates, tool.command).toBe(false);
      expect(tool.annotations.readOnlyHint).toBe(true);
    }
    // The default still lists every mcp: true command.
    expect(buildTools().length).toBe(schemaCommands().filter((command) => command.mcp).length);
  });

  it("T-024 read access adds ?access=read and can never be widened by the URL", () => {
    expect(engineUrlForAccess("ws://127.0.0.1:7653", "read")).toBe("ws://127.0.0.1:7653/?access=read");
    expect(engineUrlForAccess("ws://127.0.0.1:7653/?access=full", "read")).toBe("ws://127.0.0.1:7653/?access=read");
    expect(engineUrlForAccess("ws://127.0.0.1:7653", "full")).toBe("ws://127.0.0.1:7653");
    expect(() => engineUrlForAccess("not a url", "read")).toThrow(/invalid engine URL/);
  });
});

describe("MCP server --read-only against a headless engine", () => {
  let engine: RunningEngine | undefined;
  let session: McpSession | undefined;

  beforeAll(async () => {
    engine = await startEngine();
    session = await startMcp({ args: ["--read-only", "--engine-url", engine.url] });
  });

  afterAll(async () => {
    await session?.close();
    await engine?.stop();
  });

  const mcp = (): McpSession => {
    if (!session) throw new Error("MCP session not started");
    return session;
  };
  const engineUrl = (): string => {
    if (!engine) throw new Error("engine not started");
    return engine.url;
  };

  it("T-024 AC2 tools/list contains only mutates:false tools", async () => {
    const { tools } = await mcp().client.listTools();
    const names = tools.map((tool) => tool.name).sort();
    expect(names).toEqual([...readOnlyToolNames(), "describe_tool"].sort()); // T-192
    expect(names).toEqual(expect.arrayContaining(["get_project", "list_tracks"]));
    expect(names).not.toContain("create_track");
    for (const tool of tools) expect(tool.annotations?.readOnlyHint, tool.name).toBe(true);

    // Queries work; a mutating tool does not exist on this server.
    const project = (await call(mcp(), "get_project")) as { tracks: unknown[] };
    expect(Array.isArray(project.tracks)).toBe(true);
    const createTrack = mcp().client.callTool({ name: "create_track", arguments: { kind: "midi" } });
    await expect(createTrack).rejects.toBeInstanceOf(McpError);
    await expect(createTrack).rejects.toMatchObject({ code: ErrorCode.InvalidParams });
  });

  it("T-024 AC2 a raw track.create on a read connection is refused by the engine", async () => {
    const before = await call(mcp(), "get_project");

    const response = await rawRequest(`${engineUrl()}/?access=read`, {
      jsonrpc: "2.0",
      id: 1,
      method: "track.create",
      params: { kind: "midi" },
    });
    expect(response["result"]).toBeUndefined();
    expect(response["error"]).toMatchObject({
      code: -32012,
      data: { code: "permission_denied", method: "track.create" },
    });

    // The same through the MCP server's own client class with read access.
    const client = new EngineClient({ url: engineUrl(), access: "read" });
    try {
      await expect(client.call("track.create", { kind: "midi" })).rejects.toSatisfy(
        (error: unknown) => error instanceof EngineRpcError && error.code === "permission_denied",
      );
      await expect(client.call("track.list", {})).resolves.toHaveProperty("tracks");
    } finally {
      client.close();
    }

    expect(await call(mcp(), "get_project")).toEqual(before);
  });

  it("T-024 AC3 a full connection (no access query) can still change the project", async () => {
    const response = await rawRequest(engineUrl(), {
      jsonrpc: "2.0",
      id: 2,
      method: "track.create",
      params: { kind: "audio" },
    });
    expect(response["result"]).toBeDefined();
  });
});

describe("engine URL used by the MCP server", () => {
  let fake: WebSocketServer | undefined;
  const requestUrls: string[] = [];

  beforeAll(async () => {
    // A stand-in engine that records the request URL of each connection and answers track.list.
    fake = new WebSocketServer({ host: "127.0.0.1", port: 0 });
    fake.on("connection", (socket, request) => {
      requestUrls.push(request.url ?? "");
      socket.on("message", (data: WebSocket.RawData) => {
        const message = JSON.parse(rawText(data)) as { id: number };
        socket.send(JSON.stringify({ jsonrpc: "2.0", id: message.id, result: { tracks: [] } }));
      });
    });
    await new Promise<void>((resolve) => fake?.on("listening", resolve));
  });

  afterAll(async () => {
    await new Promise<void>((resolve) => {
      if (!fake) {
        resolve();
        return;
      }
      for (const client of fake.clients) client.terminate();
      fake.close(() => {
        resolve();
      });
    });
  });

  const fakeUrl = (): string => `ws://127.0.0.1:${(fake?.address() as AddressInfo).port}`;

  it.each([
    { args: ["--read-only"], expected: "/?access=read" },
    { args: [], expected: "/" },
  ])("T-024 AC2/AC3 MCP server with $args connects to $expected", async ({ args, expected }) => {
    requestUrls.length = 0;
    const session = await startMcp({ args: [...args, "--engine-url", fakeUrl()] });
    try {
      await call(session, "list_tracks");
      expect(requestUrls).toEqual([expected]);
    } finally {
      await session.close();
    }
  });
});

describe("MCP server --read-only with --spawn-engine", () => {
  it("T-024 AC2 lists only read-only tools and answers queries", async () => {
    const session = await startMcp({ args: ["--read-only", "--spawn-engine", engineBinary()] });
    try {
      const { tools } = await session.client.listTools();
      expect(tools.map((tool) => tool.name).sort()).toEqual([...readOnlyToolNames(), "describe_tool"].sort());
      const project = (await call(session, "get_project")) as { tracks: unknown[] };
      expect(project.tracks).toEqual([]);
    } finally {
      await session.close();
    }
  });
});
