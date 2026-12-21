// "Connect AI" dialog (T-099): the setup snippets for AI clients, built from app.getMcpInfo (the engine URL and
// the MCP server entry of the running engine). Pure functions, shared with the MCP server's test that starts
// the server exactly as the generated JSON says (mcp-server/test/connectAi.integration.test.ts).
import type { CommandResult } from "@vibe-daw/schema";
import { toAsciiJson } from "../shell/asciiJson";

export type McpInfo = CommandResult<"app.getMcpInfo">;
export type McpPlatform = McpInfo["platform"];

/** Shown instead of the MCP server path when the engine did not find it (mcpServerHint says why). */
export const MCP_SERVER_PLACEHOLDER = "<path to mcp-server/dist/main.js>";

/** How an AI client starts the MCP server: one stdio server entry. */
export interface McpLaunch {
  name: string;
  command: string;
  args: string[];
  env: { VIBE_ENGINE_URL: string };
}

/**
 * The server entry for `info`. `readOnly` adds `--read-only` (the agent can only run queries) and names the entry
 * `<name>-readonly`, so both modes can be configured side by side. `fallbackEngineUrl` (the URL the UI itself
 * uses) is taken when the engine reports none.
 */
export function mcpLaunch(
  info: McpInfo,
  { readOnly = false, fallbackEngineUrl }: { readOnly?: boolean; fallbackEngineUrl: string },
): McpLaunch {
  return {
    name: readOnly ? `${info.serverName}-readonly` : info.serverName,
    command: info.nodeCommand,
    args: [info.mcpServerPath ?? MCP_SERVER_PLACEHOLDER, ...(readOnly ? ["--read-only"] : [])],
    env: { VIBE_ENGINE_URL: info.engineUrl ?? fallbackEngineUrl },
  };
}

function mcpServersConfig(launch: McpLaunch) {
  return { mcpServers: { [launch.name]: { command: launch.command, args: launch.args, env: launch.env } } };
}

/** `{"mcpServers": {...}}`: Claude Desktop's claude_desktop_config.json and most other MCP clients. */
export function mcpJsonConfig(launch: McpLaunch): string {
  return JSON.stringify(mcpServersConfig(launch), null, 2);
}

const SHELL_SAFE = /^[A-Za-z0-9_\-./:=@%+,]+$/;
const WINDOWS_SHELL_SAFE = /^[A-Za-z0-9_\-./\\:=@+,]+$/;

/**
 * One shell word. macOS/Linux (sh, bash, zsh): single quotes, `'` written as `'\''`. Windows: double quotes, which
 * both Command Prompt and PowerShell read as one argument (a Windows path cannot contain `"`; the backslashes stay
 * as they are).
 */
export function shellQuote(value: string, platform: McpPlatform): string {
  if (platform === "windows") {
    return WINDOWS_SHELL_SAFE.test(value) ? value : `"${value.replaceAll('"', '\\"')}"`;
  }
  return SHELL_SAFE.test(value) ? value : `'${value.replaceAll("'", "'\\''")}'`;
}

function commandLine(words: readonly string[], platform: McpPlatform): string {
  return words.map((word) => shellQuote(word, platform)).join(" ");
}

/** Claude Code: `claude mcp add` for every project of this user. */
export function claudeCodeCommand(launch: McpLaunch, platform: McpPlatform): string {
  return commandLine(
    [
      "claude",
      "mcp",
      "add",
      launch.name,
      "--scope",
      "user",
      "-e",
      `VIBE_ENGINE_URL=${launch.env.VIBE_ENGINE_URL}`,
      "--",
      launch.command,
      ...launch.args,
    ],
    platform,
  );
}

/** OpenAI Codex (CLI, IDE extension and app share ~/.codex/config.toml): `codex mcp add`. */
export function codexAddCommand(launch: McpLaunch, platform: McpPlatform): string {
  return commandLine(
    [
      "codex",
      "mcp",
      "add",
      launch.name,
      "--env",
      `VIBE_ENGINE_URL=${launch.env.VIBE_ENGINE_URL}`,
      "--",
      launch.command,
      ...launch.args,
    ],
    platform,
  );
}

/**
 * The `--mcp-config` JSON of the temporary Claude Code session (T-105): one line, only ASCII, and `'` written as
 * \u0027 too. So it can sit between single quotes in sh/bash/zsh and in PowerShell without any escaping (PowerShell
 * also ends a single-quoted string at the typographic quotes U+2018-U+201B), and the console code page cannot
 * change non-ASCII characters of a path.
 */
export function claudeSessionConfigJson(launch: McpLaunch): string {
  return toAsciiJson(mcpServersConfig(launch)).replaceAll("'", "\\u0027");
}

/**
 * T-105: one Claude Code session with this server, loaded only for that session (`claude --mcp-config`; the CLI
 * stores nothing, so the user's MCP list stays as it was). Not `--strict-mcp-config`: the user's own servers stay
 * available in the session. `--mcp-config` takes several values, so nothing may follow it.
 *
 * macOS/Linux: the JSON inline, in single quotes. Windows (PowerShell 5.1 and 7): Windows PowerShell and the npm
 * `claude.cmd` shim drop or mangle double quotes inside a native command's argument, so the JSON goes into a
 * temporary file (UTF-8 without BOM via .NET) that is passed by path (PowerShell quotes a path with spaces itself)
 * and deleted when Claude exits (it stays in the temp folder if the window is closed first). Everything runs in a
 * script block, so no variable stays in the user's shell.
 */
export function claudeSessionCommand(launch: McpLaunch, platform: McpPlatform): string {
  const json = claudeSessionConfigJson(launch);
  if (platform !== "windows") return `claude --mcp-config ${shellQuote(json, platform)}`;
  return [
    "& {",
    "$config = Join-Path ([IO.Path]::GetTempPath()) ('vibe-daw-mcp-' + [guid]::NewGuid() + '.json');",
    `[IO.File]::WriteAllText($config, ${powerShellQuote(json)});`,
    "try { claude --mcp-config $config }",
    "finally { Remove-Item -LiteralPath $config -ErrorAction SilentlyContinue }",
    "}",
  ].join(" ");
}

/** A PowerShell single-quoted (verbatim) string; `'` and its typographic variants U+2018-U+201B are doubled. */
export function powerShellQuote(value: string): string {
  return `'${value.replace(/['\u2018-\u201b]/g, (quote) => quote + quote)}'`;
}

/** A TOML basic string: `"` and `\` escaped (Windows paths!), control characters as \uXXXX. */
export function tomlString(value: string): string {
  let out = '"';
  for (const char of value) {
    const code = char.codePointAt(0) ?? 0;
    if (char === '"' || char === "\\") out += `\\${char}`;
    else if (code < 0x20 || code === 0x7f) out += `\\u${code.toString(16).padStart(4, "0")}`;
    else out += char;
  }
  return `${out}"`;
}

/** A TOML key: bare when it only has letters, digits, `-` and `_`, otherwise quoted. */
function tomlKey(key: string): string {
  return /^[A-Za-z0-9_-]+$/.test(key) ? key : tomlString(key);
}

/** The `[mcp_servers.<name>]` table of Codex's config.toml. */
export function codexToml(launch: McpLaunch): string {
  const env = Object.entries(launch.env)
    .map(([key, value]) => `${tomlKey(key)} = ${tomlString(value)}`)
    .join(", ");
  return [
    `[mcp_servers.${tomlKey(launch.name)}]`,
    `command = ${tomlString(launch.command)}`,
    `args = [${launch.args.map(tomlString).join(", ")}]`,
    `env = { ${env} }`,
  ].join("\n");
}

/** Where the Claude Desktop config file is, for the engine's platform. */
export function claudeDesktopConfigPath(platform: McpPlatform): string {
  switch (platform) {
    case "windows":
      return "%APPDATA%\\Claude\\claude_desktop_config.json";
    case "macos":
      return "~/Library/Application Support/Claude/claude_desktop_config.json";
    case "linux":
      return "~/.config/Claude/claude_desktop_config.json";
  }
}

/** Where Codex keeps its config. */
export function codexConfigPath(platform: McpPlatform): string {
  return platform === "windows" ? "%USERPROFILE%\\.codex\\config.toml" : "~/.codex/config.toml";
}

/** The engine's fixed RPC port (ADR-018); the app falls back to a random port when it is taken. */
export const DEFAULT_ENGINE_PORT = 7653;

/**
 * True when `engineUrl` is not on the default port (or cannot be read): the app then runs on a fallback port that
 * changes on the next start, so a config that names it stops working after a restart.
 */
export function isEphemeralEnginePort(engineUrl: string): boolean {
  try {
    const url = new URL(engineUrl);
    // URL drops a port equal to the scheme's default (80/443); 7653 never is one.
    return url.port !== String(DEFAULT_ENGINE_PORT);
  } catch {
    return true;
  }
}
