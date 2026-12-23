// T-105 AC3: the generated PowerShell command, run by Windows PowerShell 5.1 and PowerShell 7 with a stub `claude`
// on PATH (a .cmd shim like npm's), hands Claude exactly one argument after --mcp-config: a temporary JSON file
// whose content is the server entry (path with spaces, apostrophe and non-ASCII characters). The file is gone after
// Claude exits. Runs on Windows (CI: "PowerShell temporary session command" step) and wherever pwsh is installed.
import { spawnSync } from "node:child_process";
import {
  chmodSync,
  mkdirSync,
  mkdtempSync,
  readdirSync,
  readFileSync,
  realpathSync,
  rmSync,
  writeFileSync,
} from "node:fs";
import { tmpdir } from "node:os";
import { basename, delimiter, dirname, join } from "node:path";
import { afterAll, describe, expect, it } from "vitest";
import { claudeSessionCommand, type McpInfo, mcpLaunch } from "../src/connect/mcpConfig";

const isWindows = process.platform === "win32";
const hasPwsh = (): boolean => spawnSync("pwsh", ["-NoProfile", "-Command", "exit 0"]).status === 0;
/** On Windows both shells must be there (no silent skip in CI); elsewhere pwsh only if installed. */
const shells = isWindows ? ["powershell", "pwsh"] : hasPwsh() ? ["pwsh"] : [];

const serverPath = "C:\\Users\\Jan Kowalski\\Bartek's Zażółć\\Vibe DAW\\mcp-server\\dist\\main.js";
const info: McpInfo = {
  serverName: "vibe-daw",
  nodeCommand: "node",
  platform: "windows",
  engineUrl: "ws://127.0.0.1:7653",
  mcpServerPath: serverPath,
};

interface StubRecord {
  argv: string[];
  config: string | null;
}

const STUB_SCRIPT = `import { existsSync, readFileSync, writeFileSync } from "node:fs";
const argv = process.argv.slice(2);
const file = argv[1];
const config = file !== undefined && existsSync(file) ? readFileSync(file, "utf8") : null;
writeFileSync(process.env.VIBE_STUB_OUT, JSON.stringify({ argv, config }));
`;

describe.skipIf(shells.length === 0)("T-105 PowerShell temporary session command", () => {
  const root = mkdtempSync(join(tmpdir(), "vibe-t105-ps-"));
  afterAll(() => rmSync(root, { recursive: true, force: true }));

  it.each(shells)("T-105 AC3 %s passes the config file to a stub claude and deletes it", (shell) => {
    const work = mkdtempSync(join(root, `${shell}-`));
    // Spaces and an apostrophe in the temp folder and the stub's folder, as in "C:\Users\Jan O'Brien\...".
    const temp = join(work, "temp dir it's");
    const bin = join(work, "stub bin");
    for (const dir of [temp, bin]) mkdirSync(dir);
    writeFileSync(join(bin, "claude-stub.mjs"), STUB_SCRIPT);
    if (isWindows) {
      writeFileSync(join(bin, "claude.cmd"), '@node "%~dp0claude-stub.mjs" %*\r\n');
    } else {
      writeFileSync(join(bin, "claude"), '#!/bin/sh\nexec node "$(dirname "$0")/claude-stub.mjs" "$@"\n');
      chmodSync(join(bin, "claude"), 0o755);
    }
    const command = claudeSessionCommand(
      mcpLaunch(info, { fallbackEngineUrl: "ws://127.0.0.1:1" }),
      "windows",
    );
    const script = join(work, "session.ps1");
    writeFileSync(script, command + "\n");
    const out = join(work, "stub-out.json");

    const env: Record<string, string> = {};
    for (const [key, value] of Object.entries(process.env)) {
      if (value !== undefined && key.toUpperCase() !== "PATH") env[key] = value;
    }
    const pathKey = Object.keys(process.env).find((key) => key.toUpperCase() === "PATH") ?? "PATH";
    env[pathKey] = `${bin}${delimiter}${process.env[pathKey] ?? ""}`;
    // [IO.Path]::GetTempPath(): TMP/TEMP on Windows, TMPDIR elsewhere.
    for (const name of ["TMP", "TEMP", "TMPDIR"]) env[name] = temp;
    env["VIBE_STUB_OUT"] = out;

    const run = spawnSync(
      shell,
      ["-NoProfile", "-NonInteractive", "-ExecutionPolicy", "Bypass", "-File", script],
      { env, encoding: "utf8", timeout: 60_000 },
    );
    expect(run.error).toBeUndefined();
    expect(run.stderr).toBe("");
    expect(run.status).toBe(0);

    const record = JSON.parse(readFileSync(out, "utf8")) as StubRecord;
    expect(record.argv).toHaveLength(2);
    expect(record.argv[0]).toBe("--mcp-config");
    const file = record.argv[1] ?? "";
    // The file is directly in the temp folder. Compared as canonical long paths: on the Windows runner os.tmpdir()
    // is an 8.3 short path (C:\Users\RUNNER~1\...) and [IO.Path]::GetTempPath() hands back the long form.
    expect(realpathSync.native(dirname(file))).toBe(realpathSync.native(temp));
    expect(basename(file)).toMatch(/^vibe-daw-mcp-[0-9a-f-]{36}\.json$/);
    expect(record.config).not.toBeNull();
    // UTF-8 without BOM: plain JSON.parse must accept it.
    expect(JSON.parse(record.config ?? "")).toEqual({
      mcpServers: {
        "vibe-daw": { command: "node", args: [serverPath], env: { VIBE_ENGINE_URL: "ws://127.0.0.1:7653" } },
      },
    });
    // The temporary file is deleted when Claude exits.
    expect(readdirSync(temp)).toEqual([]);
  });
});
