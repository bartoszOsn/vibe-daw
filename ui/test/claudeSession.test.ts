// T-105: the "Try it once in Claude Code" command of the Connect AI dialog: `claude --mcp-config` with the server
// entry, quoted for sh/bash/zsh (inline JSON) and PowerShell (JSON in a temporary file).
import { describe, expect, it } from "vitest";
import {
  claudeSessionCommand,
  claudeSessionConfigJson,
  type McpInfo,
  mcpLaunch,
  powerShellQuote,
} from "../src/connect/mcpConfig";

const windowsPath = "C:\\Users\\Jan Kowalski\\Bartek's Zażółć\\Vibe DAW\\mcp-server\\dist\\main.js";
const windowsInfo: McpInfo = {
  serverName: "vibe-daw",
  nodeCommand: "node",
  platform: "windows",
  engineUrl: "ws://127.0.0.1:7653",
  mcpServerPath: windowsPath,
};
const macPath = "/Users/bartek/Bartek's Music/Vibe DAW $HOME `x` \\ ł/mcp-server/dist/main.js";
const macInfo: McpInfo = { ...windowsInfo, platform: "macos", mcpServerPath: macPath };
const fallbackEngineUrl = "ws://127.0.0.1:9999";

const expectedConfig = (path: string, name = "vibe-daw", extra: string[] = []) => ({
  mcpServers: {
    [name]: { command: "node", args: [path, ...extra], env: { VIBE_ENGINE_URL: "ws://127.0.0.1:7653" } },
  },
});

/** The value of the PowerShell verbatim string starting at `text[start]` (`'...'`, `''` = one quote). */
function readPowerShellString(text: string, start: number): { value: string; end: number } {
  const isQuote = (char: string | undefined) =>
    char !== undefined && "'\u2018\u2019\u201a\u201b".includes(char);
  if (!isQuote(text[start])) throw new Error(`no string at ${start}`);
  let value = "";
  for (let index = start + 1; index < text.length; index++) {
    const char = text[index];
    if (isQuote(char)) {
      if (isQuote(text[index + 1])) {
        value += char;
        index++;
        continue;
      }
      return { value, end: index + 1 };
    }
    value += char;
  }
  throw new Error("unterminated string");
}

/** The words of a POSIX shell command made only of bare words and '...' strings (what shellQuote produces). */
function readPosixWords(text: string): string[] {
  const words: string[] = [];
  let word: string | null = null;
  for (let index = 0; index < text.length; index++) {
    const char = text[index] ?? "";
    if (char === " ") {
      if (word !== null) words.push(word);
      word = null;
    } else if (char === "'") {
      const end = text.indexOf("'", index + 1);
      if (end < 0) throw new Error("unterminated string");
      word = (word ?? "") + text.slice(index + 1, end);
      index = end;
    } else if (char === "\\") {
      word = (word ?? "") + (text[index + 1] ?? "");
      index++;
    } else {
      if (/[$`"*?;&|<>()]/.test(char)) throw new Error(`unquoted special character ${char}`);
      word = (word ?? "") + char;
    }
  }
  if (word !== null) words.push(word);
  return words;
}

describe("T-105 temporary Claude Code session command", () => {
  it("T-105 config JSON is one ASCII line without single quotes", () => {
    const json = claudeSessionConfigJson(mcpLaunch(windowsInfo, { fallbackEngineUrl }));
    expect(json).not.toContain("\n");
    expect(json).not.toContain("'");
    expect([...json].every((char) => char.charCodeAt(0) >= 0x20 && char.charCodeAt(0) < 0x7f)).toBe(true);
    expect(JSON.parse(json)).toEqual(expectedConfig(windowsPath));
  });

  it("T-105 AC3 PowerShell command is correctly quoted for a path with spaces", () => {
    const command = claudeSessionCommand(mcpLaunch(windowsInfo, { fallbackEngineUrl }), "windows");
    const prefix =
      "& { $config = Join-Path ([IO.Path]::GetTempPath()) ('vibe-daw-mcp-' + [guid]::NewGuid() + '.json'); " +
      "[IO.File]::WriteAllText($config, ";
    const suffix =
      "); try { claude --mcp-config $config } " +
      "finally { Remove-Item -LiteralPath $config -ErrorAction SilentlyContinue } }";
    expect(command.startsWith(prefix)).toBe(true);
    expect(command.endsWith(suffix)).toBe(true);

    // The JSON is exactly one verbatim string between the prefix and the suffix.
    const literal = readPowerShellString(command, prefix.length);
    expect(literal.end).toBe(command.length - suffix.length);
    expect(JSON.parse(literal.value)).toEqual(expectedConfig(windowsPath));

    // Outside the verbatim JSON string there are no double quotes, and the JSON never becomes a native argument, so
    // no native-argument quoting of PowerShell 5.1/7 or cmd.exe can touch it: claude gets a single argument after
    // --mcp-config, the file path in $config. ASCII only, so a .ps1 or the console code page cannot change it either.
    expect(prefix + suffix).not.toContain('"');
    expect([...command].every((char) => char.charCodeAt(0) < 0x80)).toBe(true);
    expect(command).toContain("C:\\\\Users\\\\Jan Kowalski\\\\Bartek\\u0027s Za\\u017c\\u00f3\\u0142\\u0107");
  });

  it("T-105 AC3 PowerShell verbatim strings double every kind of single quote", () => {
    expect(powerShellQuote("a b")).toBe("'a b'");
    expect(powerShellQuote("it's")).toBe("'it''s'");
    expect(powerShellQuote("\u2018x\u2019")).toBe("'\u2018\u2018x\u2019\u2019'");
    for (const value of ["C:\\Program Files\\Vibe DAW\\main.js", "it's \u201aodd\u201b $env:X `n"]) {
      expect(readPowerShellString(powerShellQuote(value), 0).value).toBe(value);
    }
  });

  it("T-105 POSIX command passes the inline JSON as one single-quoted word", () => {
    for (const platform of ["macos", "linux"] as const) {
      const launch = mcpLaunch({ ...macInfo, platform }, { readOnly: true, fallbackEngineUrl });
      const command = claudeSessionCommand(launch, platform);
      expect(command.startsWith("claude --mcp-config '")).toBe(true);
      const words = readPosixWords(command);
      expect(words.slice(0, 2)).toEqual(["claude", "--mcp-config"]);
      // --mcp-config takes several values: nothing may follow the JSON.
      expect(words).toHaveLength(3);
      expect(JSON.parse(words[2] ?? "")).toEqual(
        expectedConfig(macPath, "vibe-daw-readonly", ["--read-only"]),
      );
    }
  });
});
