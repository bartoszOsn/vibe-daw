// T-100 AC1: dist/main.js is self-contained. Copied alone into a temp folder (no node_modules there or in any
// parent folder), it runs with plain `node`, lists the tools over MCP and reaches a headless engine. This is the
// file the desktop app ships (app/CMakeLists.txt copies it into the app).
import { spawn, spawnSync } from "node:child_process";
import {
  copyFileSync,
  existsSync,
  mkdirSync,
  mkdtempSync,
  readdirSync,
  readFileSync,
  renameSync,
  rmSync,
  statSync,
  writeFileSync,
} from "node:fs";
import { tmpdir } from "node:os";
import { dirname, join } from "node:path";
import { Client } from "@modelcontextprotocol/sdk/client/index.js";
import { StdioClientTransport } from "@modelcontextprotocol/sdk/client/stdio.js";
import type { CallToolResult } from "@modelcontextprotocol/sdk/types.js";
import { afterAll, beforeAll, beforeEach, describe, expect, it } from "vitest";
import { replaceFile } from "../replaceFile.mjs";
import { listedTools } from "../src/server.js";
import { buildTools } from "../src/tools.js";
import { isolatedEnv, mcpServerDir, serverEntry, startEngine, type RunningEngine } from "./helpers.js";

/** Every folder from `folder` up to the filesystem root. */
function selfAndAncestors(folder: string): string[] {
  const folders = [folder];
  while (dirname(folders[folders.length - 1] ?? folder) !== folders[folders.length - 1])
    folders.push(dirname(folders[folders.length - 1] ?? folder));
  return folders;
}

describe("T-100 self-contained MCP server bundle", () => {
  let engine: RunningEngine;
  let sandbox: string;
  let copiedEntry: string;

  beforeAll(async () => {
    engine = await startEngine();
    sandbox = mkdtempSync(join(tmpdir(), "vibe-mcp-bundle-"));
    // The layout of the desktop app: <app folder>/mcp-server/dist/main.js.
    copiedEntry = join(sandbox, "Vibe DAW", "mcp-server", "dist", "main.js");
    mkdirSync(dirname(copiedEntry), { recursive: true });
    copyFileSync(serverEntry, copiedEntry);
  });
  afterAll(async () => {
    await engine.stop();
    rmSync(sandbox, { recursive: true, force: true });
  });

  it("T-100 AC1 the build bundles every npm dependency and writes their licenses", () => {
    const source = readFileSync(serverEntry, "utf8");
    // No import of a bare package specifier is left in the bundle: only node: built-ins.
    const bareImports = [...source.matchAll(/^import\s.*?from\s+"([^"]+)";?$/gm)]
      .map((match) => match[1] ?? "")
      .filter((specifier) => !specifier.startsWith("node:"));
    expect(bareImports).toEqual([]);

    const notices = readFileSync(join(mcpServerDir, "dist", "THIRD_PARTY_LICENSES.txt"), "utf8");
    for (const name of ["@modelcontextprotocol/sdk", "ws", "zod", "ajv"]) expect(notices).toContain(`\n${name} `);
  });

  // run-scenario.sh builds while other test files start servers; an empty main.js would exit with 0 and no output.
  it("T-124 main.js is complete at every moment while another build replaces it", async () => {
    // An older, working main.js, so that the build does not find it unchanged. Put there in one step as well: other
    // test files start servers from it.
    const current = readFileSync(serverEntry);
    const older = Buffer.concat([current, Buffer.from("\n// an older build\n")]);
    await replaceFile(serverEntry, older);

    const sizes = new Set([statSync(serverEntry).size]);
    const build = spawn(process.execPath, ["build.mjs"], { cwd: mcpServerDir, stdio: "inherit" });
    let exitCode: number | null | undefined;
    build.once("exit", (code) => (exitCode = code));
    while (exitCode === undefined) {
      sizes.add(statSync(serverEntry).size);
      await new Promise((resolve) => setImmediate(resolve));
    }
    sizes.add(statSync(serverEntry).size);
    expect(exitCode).toBe(0);
    expect([...sizes]).toEqual([older.length, current.length]); // the older one, then the new one, nothing between
    expect(readFileSync(serverEntry).equals(current)).toBe(true);
    expect(existsSync(`${serverEntry}.${build.pid}.tmp`)).toBe(false);
  });

  describe("T-124 replaceFile", () => {
    const failure = (code: string) => Object.assign(new Error(code), { code });
    let folder: string;
    let file: string;

    beforeEach(() => {
      folder = mkdtempSync(join(sandbox, "replace-"));
      file = join(folder, "main.js");
      writeFileSync(file, "old");
    });

    it.each(["EPERM", "EACCES", "EBUSY"])("tries again while the rename fails with %s", async (code) => {
      let attempts = 0;
      await replaceFile(file, Buffer.from("new"), (from, to) => {
        expect(readFileSync(to, "utf8")).toBe("old");
        if (++attempts < 4) throw failure(code);
        renameSync(from, to);
      });
      expect(attempts).toBe(4);
      expect(readFileSync(file, "utf8")).toBe("new");
      expect(readdirSync(folder)).toEqual(["main.js"]);
    });

    it.each([
      ["EPERM", 11], // the file stays busy
      ["ENOSPC", 1], // waiting does not help
    ])("keeps the old file and removes the temporary one when it gives up after %s", async (code, expected) => {
      let attempts = 0;
      const replaced = replaceFile(file, Buffer.from("new"), () => {
        ++attempts;
        throw failure(code);
      });
      await expect(replaced).rejects.toThrow(code);
      expect(attempts).toBe(expected);
      expect(readFileSync(file, "utf8")).toBe("old");
      expect(readdirSync(folder)).toEqual(["main.js"]);
    });
  });

  it("T-100 AC1 the bundle copied to a temp folder without node_modules runs with plain node and lists the tools", async () => {
    for (const folder of selfAndAncestors(dirname(copiedEntry)))
      expect(existsSync(join(folder, "node_modules")), `${folder}/node_modules`).toBe(false);

    // --help runs without any engine and exits 0.
    const help = spawnSync(process.execPath, [copiedEntry, "--help"], { cwd: sandbox, encoding: "utf8" });
    expect(help.status, help.stderr).toBe(0);
    expect(help.stdout + help.stderr).toContain("--engine-url");

    const home = mkdtempSync(join(sandbox, "home-"));
    const env = isolatedEnv(home);
    delete env["NODE_PATH"];
    delete env["NODE_OPTIONS"];
    const transport = new StdioClientTransport({
      command: "node",
      args: [copiedEntry, "--engine-url", engine.url],
      cwd: sandbox,
      env,
      stderr: "inherit",
    });
    const client = new Client({ name: "vibe-daw-bundle-test", version: "0.0.0" });
    try {
      await client.connect(transport);
      const { tools } = await client.listTools();
      expect(tools.map((tool) => tool.name).sort()).toEqual(
        listedTools(buildTools())
          .map((tool) => tool.name)
          .sort(),
      );

      // A tool call goes over the bundled WebSocket client to the engine.
      const result = (await client.callTool({ name: "get_mcp_info_app", arguments: {} })) as CallToolResult;
      expect(result.isError ?? false, JSON.stringify(result.content)).toBe(false);
      const info = result.structuredContent as { engineUrl?: string } | undefined;
      expect(info?.engineUrl).toBe(engine.url);
    } finally {
      await client.close();
    }
  });
});
