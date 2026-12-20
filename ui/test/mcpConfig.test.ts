// T-099: setup snippets of the "Connect AI" dialog - JSON, shell commands and TOML with correct quoting.
import { describe, expect, it } from "vitest";
import {
  claudeCodeCommand,
  codexAddCommand,
  codexToml,
  isEphemeralEnginePort,
  MCP_SERVER_PLACEHOLDER,
  type McpInfo,
  mcpJsonConfig,
  mcpLaunch,
  shellQuote,
  tomlString,
} from "../src/connect/mcpConfig";

const windowsPath = "C:\\Users\\Zażółć Gęślą\\Vibe DAW\\mcp-server\\dist\\main.js";
const windowsInfo: McpInfo = {
  serverName: "vibe-daw",
  nodeCommand: "node",
  platform: "windows",
  engineUrl: "ws://127.0.0.1:7653",
  mcpServerPath: windowsPath,
};
const macInfo: McpInfo = {
  ...windowsInfo,
  platform: "macos",
  mcpServerPath: "/Users/bartek/Bartek's Music/Vibe DAW/mcp-server/dist/main.js",
};
const fallbackEngineUrl = "ws://127.0.0.1:9999";

describe("T-099 Connect AI snippets", () => {
  it("T-099 AC2 JSON config has mcpServers.vibe-daw with command, args and env of the engine", () => {
    const launch = mcpLaunch(windowsInfo, { fallbackEngineUrl });
    const parsed = JSON.parse(mcpJsonConfig(launch)) as unknown;
    expect(parsed).toEqual({
      mcpServers: {
        "vibe-daw": { command: "node", args: [windowsPath], env: { VIBE_ENGINE_URL: "ws://127.0.0.1:7653" } },
      },
    });
    // Backslashes are escaped in the JSON text.
    expect(mcpJsonConfig(launch)).toContain("C:\\\\Users\\\\");
  });

  it("T-099 read-only variant adds --read-only under a separate name", () => {
    const launch = mcpLaunch(windowsInfo, { readOnly: true, fallbackEngineUrl });
    expect(launch.name).toBe("vibe-daw-readonly");
    expect(launch.args).toEqual([windowsPath, "--read-only"]);
  });

  it("T-099 missing server path and engine URL fall back to a placeholder and the UI's URL", () => {
    const launch = mcpLaunch(
      { serverName: "vibe-daw", nodeCommand: "node", platform: "windows", mcpServerHint: "not found" },
      { fallbackEngineUrl },
    );
    expect(launch.args).toEqual([MCP_SERVER_PLACEHOLDER]);
    expect(launch.env.VIBE_ENGINE_URL).toBe(fallbackEngineUrl);
  });

  it("T-099 shell quoting: double quotes on Windows, single quotes elsewhere", () => {
    expect(shellQuote("node", "windows")).toBe("node");
    expect(shellQuote("C:\\Program Files\\x.js", "windows")).toBe('"C:\\Program Files\\x.js"');
    expect(shellQuote("/opt/vibe/main.js", "linux")).toBe("/opt/vibe/main.js");
    expect(shellQuote("/a b/it's.js", "macos")).toBe("'/a b/it'\\''s.js'");
  });

  it("T-099 Claude Code and Codex commands", () => {
    expect(claudeCodeCommand(mcpLaunch(windowsInfo, { fallbackEngineUrl }), "windows")).toBe(
      `claude mcp add vibe-daw --scope user -e VIBE_ENGINE_URL=ws://127.0.0.1:7653 -- node "${windowsPath}"`,
    );
    expect(codexAddCommand(mcpLaunch(macInfo, { readOnly: true, fallbackEngineUrl }), "macos")).toBe(
      "codex mcp add vibe-daw-readonly --env VIBE_ENGINE_URL=ws://127.0.0.1:7653 -- node " +
        "'/Users/bartek/Bartek'\\''s Music/Vibe DAW/mcp-server/dist/main.js' --read-only",
    );
  });

  it("T-099 Codex config.toml escapes backslashes and quotes", () => {
    expect(tomlString('a\\b"c\n')).toBe('"a\\\\b\\"c\\u000a"');
    expect(codexToml(mcpLaunch(windowsInfo, { fallbackEngineUrl }))).toBe(
      [
        "[mcp_servers.vibe-daw]",
        'command = "node"',
        'args = ["C:\\\\Users\\\\Zażółć Gęślą\\\\Vibe DAW\\\\mcp-server\\\\dist\\\\main.js"]',
        'env = { VIBE_ENGINE_URL = "ws://127.0.0.1:7653" }',
      ].join("\n"),
    );
  });

  it("T-099 review: only the default engine port 7653 survives a restart", () => {
    expect(isEphemeralEnginePort("ws://127.0.0.1:7653")).toBe(false);
    expect(isEphemeralEnginePort("ws://127.0.0.1:7653/?access=read")).toBe(false);
    expect(isEphemeralEnginePort("ws://127.0.0.1:41234")).toBe(true);
    expect(isEphemeralEnginePort("ws://127.0.0.1")).toBe(true);
    expect(isEphemeralEnginePort("not a url")).toBe(true);
  });
});
