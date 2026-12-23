// Unit tests of callTool error mapping (fake transport, no engine).
import { describe, expect, it } from "vitest";
import {
  DEFAULT_REQUEST_TIMEOUT_MS,
  EngineClient,
  EngineConnectionError,
  EngineExitedError,
  EngineTimeoutError,
} from "../src/engineClient.js";
import { callTool, type CommandTransport } from "../src/server.js";
import { buildTools } from "../src/tools.js";

const getProject = buildTools().find((tool) => tool.name === "get_project");

function failingWith(error: Error): CommandTransport {
  return { request: () => Promise.reject(error) };
}

async function errorOf(error: Error): Promise<{ code: string; message: string; data?: unknown }> {
  if (!getProject) throw new Error("get_project tool missing");
  const result = await callTool(failingWith(error), getProject, {});
  expect(result.isError).toBe(true);
  const first = result.content[0];
  if (first?.type !== "text") throw new Error("expected text content");
  return (JSON.parse(first.text) as { error: { code: string; message: string; data?: unknown } }).error;
}

describe("callTool error mapping", () => {
  it("T-010 a request timeout is engine_timeout", async () => {
    expect((await errorOf(new EngineTimeoutError("slow"))).code).toBe("engine_timeout");
  });

  it("T-010 a spawned engine exit is engine_exited with exit code and signal", async () => {
    const error = await errorOf(new EngineExitedError("gone", 3, null));
    expect(error).toEqual({ code: "engine_exited", message: "gone", data: { exitCode: 3, signal: null } });
  });

  it("T-010 an unreachable engine is engine_unavailable", async () => {
    expect((await errorOf(new EngineConnectionError("no"))).code).toBe("engine_unavailable");
  });

  it("T-010 the engine request timeout is below the MCP SDK client default (60 s)", () => {
    expect(DEFAULT_REQUEST_TIMEOUT_MS).toBeLessThan(60_000);
  });

  it("T-010 a request that gets no answer fails with EngineTimeoutError", async () => {
    // A WebSocket server that accepts connections but never answers.
    const { WebSocketServer } = await import("ws");
    const wss = new WebSocketServer({ host: "127.0.0.1", port: 0 });
    await new Promise<void>((resolve) =>
      wss.once("listening", () => {
        resolve();
      }),
    );
    const address = wss.address();
    if (address === null || typeof address === "string") throw new Error("no TCP address");
    const client = new EngineClient({ url: `ws://127.0.0.1:${address.port}`, requestTimeoutMs: 200 });
    try {
      await expect(client.request("project.get", {})).rejects.toBeInstanceOf(EngineTimeoutError);
    } finally {
      client.close();
      await new Promise<void>((resolve) => {
        wss.close(() => {
          resolve();
        });
      });
    }
  });
});
