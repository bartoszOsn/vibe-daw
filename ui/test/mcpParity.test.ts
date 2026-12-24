// T-025: UI-to-MCP parity check (scripts/mcpParity.ts) and the raw WebSocket lint rule.
import { spawnSync } from "node:child_process";
import { readdirSync, readFileSync } from "node:fs";
import { join } from "node:path";
import { ESLint } from "eslint";
import { describe, expect, it } from "vitest";
import {
  type Analysis,
  analyzeUi,
  loadSchemaCommands,
  parityProblems,
  schemaDir,
  subscriptions,
  uiDir,
} from "../scripts/mcpParity";

const fixtures = join(uiDir, "test", "fixtures", "mcpParity");
const fixtureSchema = join(fixtures, "schema");
const fixture = (name: string): string => join(fixtures, `${name}.ts`);
const realSchema = loadSchemaCommands(schemaDir);

function methods(analysis: Analysis): string[] {
  return [...new Set(analysis.calls.map((call) => call.method))].sort();
}

function runCli(args: string[]): { status: number | null; stdout: string; stderr: string } {
  const result = spawnSync(
    process.execPath,
    ["--experimental-strip-types", "--no-warnings", join(uiDir, "scripts", "mcpParity.ts"), ...args],
    { cwd: uiDir, encoding: "utf8" },
  );
  return { status: result.status, stdout: result.stdout, stderr: result.stderr };
}

/** Source files of ui/src, recursively. */
function sourceFiles(dir: string): string[] {
  return readdirSync(dir, { withFileTypes: true }).flatMap((entry) => {
    const path = join(dir, entry.name);
    if (entry.isDirectory()) return sourceFiles(path);
    return /\.tsx?$/.test(entry.name) ? [path] : [];
  });
}

describe("T-025 AC1 parity check", () => {
  const tree = analyzeUi();

  it("T-025 AC1 passes on the current tree: every UI command is in schema/ with mcp: true", () => {
    expect(parityProblems(tree, realSchema)).toEqual([]);
    const used = methods(tree);
    // Direct calls, edit.batch entries (batchEntry) and a generic wrapper narrowed to a literal union
    // (Transport.tsx) are all collected.
    expect(used).toEqual(expect.arrayContaining(["project.get", "edit.batch", "clip.move", "clip.delete"]));
    expect(used).toEqual(expect.arrayContaining(["transport.play", "transport.stop", "transport.setTempo"]));
    expect(tree.calls.some((call) => call.kind === "batchEntry" && call.method === "clip.split")).toBe(true);
  });

  it("T-025 AC1 sees every textual call site in ui/src (cross-check against the source text)", () => {
    // Every `.call(` / `batchEntry(` written in ui/src (outside the client's own declarations) must be a
    // collected command call; a miss would mean the type-based resolution lost a call.
    const collected = new Set(tree.calls.map((call) => `${call.file}:${String(call.line)}`));
    const missed: string[] = [];
    for (const path of sourceFiles(join(uiDir, "src"))) {
      const file = path.slice(uiDir.length + 1).replaceAll("\\", "/");
      readFileSync(path, "utf8")
        .split("\n")
        .forEach((text, index) => {
          if (!/(\.call\(|\bbatchEntry\()/.test(text) || /^\s*(export )?function |^\s*\*|^\s*\/\//.test(text))
            return;
          const line = index + 1;
          // A call may span lines: accept a collected call starting on this line or the next one.
          if (!collected.has(`${file}:${String(line)}`) && !collected.has(`${file}:${String(line - 1)}`))
            missed.push(`${file}:${String(line)}: ${text.trim()}`);
        });
    }
    expect(missed).toEqual([]);
  });

  it("T-025 AC1 collects calls, edit.batch entries and BatchCommand literals of a fixture", () => {
    const analysis = analyzeUi([fixture("valid")]);
    expect(analysis.findings).toEqual([]);
    expect(parityProblems(analysis, realSchema)).toEqual([]);
    expect(methods(analysis)).toEqual([
      "clip.delete",
      "clip.split",
      "edit.batch",
      "project.get",
      "track.delete",
      "track.rename",
      "transport.get",
      "transport.play",
      "transport.stop",
    ]);
    expect(analysis.calls.find((call) => call.method === "clip.split")?.kind).toBe("BatchCommand");
  });

  it("T-025 AC1 fails naming an unknown command (call, batchEntry and BatchCommand literal)", () => {
    const problems = parityProblems(analyzeUi([fixture("unknownCommand")]), realSchema);
    expect(problems).toHaveLength(3);
    expect(problems[0]).toMatch(/unknownCommand\.ts:9: unknown command "clip\.teleport" \(call\)/);
    expect(problems[1]).toMatch(/unknownCommand\.ts:10: unknown command "track\.explode" \(batchEntry\)/);
    expect(problems[2]).toMatch(/unknownCommand\.ts:10: unknown command "notes\.sing" \(BatchCommand\)/);
  });

  it("T-025 AC1 fails naming a command with mcp: false (also inside an edit.batch)", () => {
    const commands = loadSchemaCommands(fixtureSchema);
    expect(commands.get("debug.dumpState")?.mcp).toBe(false);
    const problems = parityProblems(analyzeUi([fixture("mcpFalse")]), commands);
    expect(problems).toHaveLength(2);
    expect(problems[0]).toMatch(/mcpFalse\.ts:9: command "debug\.dumpState" \(call\) has mcp: false/);
    expect(problems[1]).toMatch(/mcpFalse\.ts:12: command "debug\.flush" \(batchEntry\) has mcp: false/);
  });

  it("T-127 accepts the listed subscription commands with mcp: false, and only while they change nothing", () => {
    expect([...subscriptions.keys()]).toEqual(["live.watch", "live.unwatch"]);
    for (const name of subscriptions.keys())
      expect(realSchema.get(name)).toMatchObject({ mcp: false, mutates: false });
    const mcpFalse = [...realSchema.values()]
      .filter((command) => !command.mcp)
      .map((command) => command.name);
    expect(mcpFalse.sort()).toEqual([...subscriptions.keys()].sort());

    const analysis = analyzeUi([fixture("subscription")]);
    expect(methods(analysis)).toEqual(expect.arrayContaining(["live.unwatch", "live.watch"]));
    expect(parityProblems(analysis, realSchema)).toEqual([]);
    const watch = realSchema.get("live.watch");
    if (watch === undefined) throw new Error("no live.watch");
    const mutating = new Map(realSchema).set("live.watch", { ...watch, mutates: true });
    expect(parityProblems(analysis, mutating)).toHaveLength(1);
  });

  it("T-127 refuses a subscription whose counterpart for agents is missing, no MCP tool or no query", () => {
    const analysis = analyzeUi([fixture("subscription")]);
    const counterpart = realSchema.get("live.getData");
    if (counterpart === undefined) throw new Error("no live.getData");
    expect(new Set(subscriptions.values())).toEqual(new Set(["live.getData"]));
    expect(counterpart).toMatchObject({ mcp: true, mutates: false });
    const without = new Map(realSchema);
    without.delete("live.getData");
    const calls = ["live.watch", "live.unwatch"].length;
    expect(parityProblems(analysis, without)).toHaveLength(calls);
    for (const change of [{ mcp: false }, { mutates: true }])
      expect(
        parityProblems(analysis, new Map(realSchema).set("live.getData", { ...counterpart, ...change })),
      ).toHaveLength(calls);
  });

  it("T-025 AC1 fails when a command name is not statically known or the client method escapes", () => {
    const analysis = analyzeUi([fixture("dynamic")]);
    // Only the client's own edit.batch call (src/engine/batch.ts, imported by the fixture) is collected.
    expect(analysis.calls.filter((call) => call.file.startsWith("test/"))).toEqual([]);
    expect(analysis.findings.map((f) => `${f.kind}:${String(f.line)}`)).toEqual([
      "dynamic-method:9", // client.call(method: string)
      "dynamic-method:10", // BatchCommand literal with method: string
      "dynamic-method:15", // batchEntry(method: N extends CommandName)
      "escaping-reference:18", // client.call.bind(client)
      "escaping-reference:19", // const alsoEscaped = batchEntry
    ]);
    expect(parityProblems(analysis, realSchema)).toHaveLength(5);
  });

  it("T-025 AC1 CLI exits non-zero naming the command, and 0 on the current tree", () => {
    const failing = runCli(["--schema", fixtureSchema, fixture("mcpFalse")]);
    expect(failing.status).toBe(1);
    expect(failing.stderr).toContain('command "debug.dumpState" (call) has mcp: false');
    expect(failing.stderr).toContain("FAILED (2 problem(s))");

    const unknown = runCli([fixture("unknownCommand")]);
    expect(unknown.status).toBe(1);
    expect(unknown.stderr).toContain('unknown command "clip.teleport"');

    const ok = runCli([]);
    expect(ok.stderr).toBe("");
    expect(ok.status).toBe(0);
    expect(ok.stdout).toMatch(/^mcp-parity: OK, the UI uses \d+ commands, all with mcp: true: /);
  });
});

describe("T-025 AC2 raw WebSocket outside the typed client", () => {
  it("T-025 AC2 the parity check rejects new WebSocket and WebSocket.send outside src/engine/rpcClient.ts", () => {
    const analysis = analyzeUi([fixture("rawWebSocket")]);
    expect(analysis.findings.map((f) => `${f.kind}:${String(f.line)}`)).toEqual([
      "raw-websocket:3", // new WebSocket(url)
      "raw-websocket:4", // socket.send(...)
      "raw-websocket:5", // new globalThis.WebSocket(url)
      "raw-websocket:7", // new impl(url), impl: typeof WebSocket
    ]);
    // The typed client itself (part of the analysed UI program) is allowed to use WebSocket.
    expect(analyzeUi().findings).toEqual([]);
  });

  const eslint = new ESLint({ cwd: uiDir });
  const rawCode = readFileSync(fixture("rawWebSocket"), "utf8");
  const restricted = (messages: ESLint.LintResult["messages"]): string[] =>
    messages
      .filter((m) => m.ruleId === "no-restricted-globals" || m.ruleId === "no-restricted-properties")
      .map((m) => `${String(m.ruleId)}:${String(m.line)}`);

  it("T-025 AC2 ESLint rejects raw WebSocket use in ui/src outside the typed client", async () => {
    const [result] = await eslint.lintText(rawCode, { filePath: join(uiDir, "src", "parityFixture.ts") });
    expect(restricted(result?.messages ?? [])).toEqual([
      // Type-only references (`typeof WebSocket`, line 2) are not values; the parity check catches `new impl`.
      "no-restricted-globals:3", // new WebSocket(url)
      "no-restricted-properties:5", // globalThis.WebSocket
    ]);
    expect(result?.messages.find((m) => m.ruleId === "no-restricted-globals")?.message).toContain(
      "EngineClient",
    );
  });

  it("T-025 AC2 ESLint allows WebSocket in src/engine/rpcClient.ts", async () => {
    const [result] = await eslint.lintText(rawCode, {
      filePath: join(uiDir, "src", "engine", "rpcClient.ts"),
    });
    expect(restricted(result?.messages ?? [])).toEqual([]);
  });
});
