// T-099 AC3: the "Connect AI" dialog's JSON config (built from app.getMcpInfo by the UI's own code) starts a
// working MCP server: launched exactly as the JSON says (command, args, env), against a headless engine, it lists
// the tools over MCP and reaches that engine.
import { mkdtempSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { join, resolve } from "node:path";
import { Client } from "@modelcontextprotocol/sdk/client/index.js";
import { StdioClientTransport } from "@modelcontextprotocol/sdk/client/stdio.js";
import type { CallToolResult } from "@modelcontextprotocol/sdk/types.js";
import { afterAll, beforeAll, describe, expect, it } from "vitest";
import { mcpJsonConfig, mcpLaunch } from "../../ui/src/connect/mcpConfig.js";
import { EngineClient } from "../src/engineClient.js";
import { listedTools } from "../src/server.js";
import { buildTools } from "../src/tools.js";
import { isolatedEnv, serverEntry, startEngine, type RunningEngine } from "./helpers.js";

interface ServerEntry {
  command: string;
  args: string[];
  env: Record<string, string>;
}

describe("T-099 Connect AI JSON config", () => {
  let engine: RunningEngine;
  beforeAll(async () => {
    engine = await startEngine();
  });
  afterAll(async () => {
    await engine.stop();
  });

  it("T-099 AC3 starting the MCP server exactly as the generated JSON says lists the tools", async () => {
    const engineClient = new EngineClient({ url: engine.url });
    const info = await engineClient.call("app.getMcpInfo", {});
    engineClient.close();

    // The engine (build/linux-debug/bin/vibe-engine) finds this repository's server bundle in a parent folder.
    expect(info.engineUrl).toBe(engine.url);
    expect(info.mcpServerHint).toBeUndefined();
    expect(info.mcpServerPath).toBe(resolve(serverEntry));
    expect(info.nodeCommand).toBe("node");

    const json = mcpJsonConfig(mcpLaunch(info, { fallbackEngineUrl: "ws://127.0.0.1:1" }));
    const config = JSON.parse(json) as { mcpServers: Record<string, ServerEntry> };
    const entry = config.mcpServers["vibe-daw"];
    if (entry === undefined) throw new Error(`no mcpServers.vibe-daw in ${json}`);

    const home = mkdtempSync(join(tmpdir(), "vibe-mcp-connect-ai-"));
    const transport = new StdioClientTransport({
      command: entry.command,
      args: entry.args,
      env: { ...isolatedEnv(home), ...entry.env },
      stderr: "inherit",
    });
    const client = new Client({ name: "vibe-daw-connect-ai-test", version: "0.0.0" });
    try {
      await client.connect(transport);
      const { tools } = await client.listTools();
      const names = tools.map((tool) => tool.name).sort();
      expect(names).toEqual(
        listedTools(buildTools())
          .map((tool) => tool.name)
          .sort(),
      );
      expect(names).toContain("get_mcp_info_app");

      // The configured VIBE_ENGINE_URL points at the headless engine.
      const result = (await client.callTool({ name: "get_mcp_info_app", arguments: {} })) as CallToolResult;
      expect(result.isError ?? false).toBe(false);
      expect(result.structuredContent).toMatchObject({ engineUrl: engine.url, mcpServerPath: info.mcpServerPath });
    } finally {
      await client.close();
      rmSync(home, { recursive: true, force: true });
    }
  });
});
