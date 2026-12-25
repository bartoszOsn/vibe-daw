// T-105 AC2: the "Try it once in Claude Code" command for macOS/Linux (built from app.getMcpInfo by the UI's own
// code), run by sh, bash and (when installed) zsh with a stub `claude` on PATH, passes one --mcp-config JSON; the
// MCP server started exactly as that JSON says lists the tools against a headless engine. The command writes
// nothing: HOME and the working folder stay empty (no ~/.claude.json, no .mcp.json). The server bundle is copied to
// a folder with spaces, an apostrophe and non-ASCII characters to prove the quoting.
import { spawnSync } from "node:child_process";
import {
  chmodSync,
  copyFileSync,
  mkdirSync,
  mkdtempSync,
  readdirSync,
  readFileSync,
  rmSync,
  writeFileSync,
} from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { Client } from "@modelcontextprotocol/sdk/client/index.js";
import { StdioClientTransport } from "@modelcontextprotocol/sdk/client/stdio.js";
import type { CallToolResult } from "@modelcontextprotocol/sdk/types.js";
import { afterAll, beforeAll, describe, expect, it } from "vitest";
import { claudeSessionCommand, mcpLaunch } from "../../ui/src/connect/mcpConfig.js";
import { EngineClient } from "../src/engineClient.js";
import { listedTools } from "../src/server.js";
import { buildTools } from "../src/tools.js";
import { isolatedEnv, serverEntry, startEngine, type RunningEngine } from "./helpers.js";

interface ServerEntry {
  command: string;
  args: string[];
  env: Record<string, string>;
}

/** zsh runs only where it is installed (the UI text names bash or zsh; macOS has zsh as its default shell). */
const hasZsh = spawnSync("zsh", ["-c", "exit 0"]).status === 0;

/** Records its arguments as JSON lines in $VIBE_STUB_OUT (outside HOME) and exits like a finished session. */
const STUB_CLAUDE = `#!/bin/sh
exec node -e 'require("node:fs").writeFileSync(process.env.VIBE_STUB_OUT, JSON.stringify(process.argv.slice(1)))' -- "$@"
`;

describe("T-105 temporary Claude Code session command (POSIX)", () => {
  let engine: RunningEngine;
  let root: string;
  beforeAll(async () => {
    engine = await startEngine();
    root = mkdtempSync(join(tmpdir(), "vibe-t105-session-"));
  });
  afterAll(async () => {
    await engine.stop();
    rmSync(root, { recursive: true, force: true });
  });

  const runSession = async (shell: string): Promise<void> => {
    const engineClient = new EngineClient({ url: engine.url });
    const info = await engineClient.call("app.getMcpInfo", {});
    engineClient.close();
    expect(info.engineUrl).toBe(engine.url);
    expect(info.mcpServerPath).toBeDefined();

    const work = mkdtempSync(join(root, `${shell}-`));
    const serverDir = join(work, "Bartek's Vibe DAW ł", "mcp server");
    const bin = join(work, "stub bin");
    const home = join(work, "home");
    const cwd = join(work, "project");
    for (const dir of [serverDir, bin, home, cwd]) mkdirSync(dir, { recursive: true });
    const serverPath = join(serverDir, "main.js");
    copyFileSync(serverEntry, serverPath);
    writeFileSync(join(bin, "claude"), STUB_CLAUDE);
    chmodSync(join(bin, "claude"), 0o755);
    const out = join(work, "stub-args.json");

    const platform = process.platform === "darwin" ? "macos" : "linux";
    const command = claudeSessionCommand(
      mcpLaunch({ ...info, mcpServerPath: serverPath }, { fallbackEngineUrl: "ws://127.0.0.1:1" }),
      platform,
    );
    const env = isolatedEnv(home);
    env["PATH"] = `${bin}:${process.env["PATH"] ?? ""}`;
    env["VIBE_STUB_OUT"] = out;
    const run = spawnSync(shell, ["-c", command], { cwd, env, encoding: "utf8", timeout: 60_000 });
    expect(run.error).toBeUndefined();
    expect(run.stderr).toBe("");
    expect(run.status).toBe(0);

    // Nothing written: no Claude config in HOME, no .mcp.json in the working folder.
    expect(readdirSync(home)).toEqual([]);
    expect(readdirSync(cwd)).toEqual([]);

    const argv = JSON.parse(readFileSync(out, "utf8")) as string[];
    expect(argv).toHaveLength(2);
    expect(argv[0]).toBe("--mcp-config");
    const config = JSON.parse(argv[1] ?? "") as { mcpServers: Record<string, ServerEntry> };
    expect(Object.keys(config.mcpServers)).toEqual(["vibe-daw"]);
    const entry = config.mcpServers["vibe-daw"];
    if (entry === undefined) throw new Error(`no mcpServers.vibe-daw in ${argv[1]}`);
    expect(entry).toEqual({
      command: info.nodeCommand,
      args: [serverPath],
      env: { VIBE_ENGINE_URL: engine.url },
    });

    // Start the server exactly as the config says (what Claude Code does for a stdio entry).
    const serverHome = mkdtempSync(join(root, "server-home-"));
    const transport = new StdioClientTransport({
      command: entry.command,
      args: entry.args,
      env: { ...isolatedEnv(serverHome), ...entry.env },
      stderr: "inherit",
    });
    const client = new Client({ name: "vibe-daw-session-test", version: "0.0.0" });
    try {
      await client.connect(transport);
      const { tools } = await client.listTools();
      expect(tools.map((tool) => tool.name).sort()).toEqual(
        listedTools(buildTools())
          .map((tool) => tool.name)
          .sort(),
      );
      const result = (await client.callTool({ name: "get_mcp_info_app", arguments: {} })) as CallToolResult;
      expect(result.isError ?? false).toBe(false);
      expect(result.structuredContent).toMatchObject({ engineUrl: engine.url });
    } finally {
      await client.close();
      rmSync(serverHome, { recursive: true, force: true });
    }
  };

  const title =
    "T-105 AC2 %s: the command passes an MCP config that starts the server and lists the tools, writing no config";
  it.each(["sh", "bash"])(title, runSession);
  it.skipIf(!hasZsh)(title.replace("%s", "zsh"), () => runSession("zsh"));
});
