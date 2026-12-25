// T-192: the size of the tool list an agent gets, and describe_tool for what it leaves out (no engine needed).
import { Client } from "@modelcontextprotocol/sdk/client/index.js";
import { InMemoryTransport } from "@modelcontextprotocol/sdk/inMemory.js";
import type { CallToolResult, Tool } from "@modelcontextprotocol/sdk/types.js";
import { commandRegistry, typeDocs } from "@vibe-daw/schema";
import { afterAll, beforeAll, describe, expect, it } from "vitest";
import { createMcpServer, type CommandTransport } from "../src/server.js";
import { buildTools, toolNameForCommand, withToolNames } from "../src/tools.js";

/**
 * The recorded budget (docs/decisions/T-192.md), in UTF-8 bytes of JSON. Every byte is in the context of every agent
 * for the whole session. T-192 left the list at 168 KB with 119 tools; the total leaves room for phase 2.
 */
const MAX_TOTAL_BYTES = 240_000;
const MAX_TOOL_BYTES = 6_000;
/** Claude Code 2.1.357 cuts a description after 4096 characters without telling the agent what is missing. */
const MAX_DESCRIPTION_CHARS = 2_048;

const HOW_TO_FIX =
  'Shorten the texts in schema/commands: move rare cases of the description to "details" (agents read them with ' +
  "describe_tool), do not repeat a parameter's description in the command's. Keep units, ranges, defaults, side " +
  'effects and errors. See "Text for agents" in schema/README.md; do not raise the budget without an ADR.';

const bytes = (value: unknown): number => Buffer.byteLength(JSON.stringify(value), "utf8");

const noEngine: CommandTransport = { request: () => Promise.reject(new Error("the engine was called")) };

async function connect(readOnly = false): Promise<Client> {
  const server = createMcpServer(noEngine, buildTools(undefined, { readOnly }), { readOnly });
  const client = new Client({ name: "test", version: "1" });
  const [clientSide, serverSide] = InMemoryTransport.createLinkedPair();
  await Promise.all([server.connect(serverSide), client.connect(clientSide)]);
  return client;
}

describe("T-192 tool list", () => {
  let client: Client;
  let tools: Tool[];

  const describeTool = async (args: Record<string, unknown>): Promise<{ isError: boolean; value: unknown }> => {
    const result = (await client.callTool({ name: "describe_tool", arguments: args })) as CallToolResult;
    const [first] = result.content;
    if (first?.type !== "text") throw new Error("expected text");
    return { isError: result.isError === true, value: JSON.parse(first.text) };
  };

  beforeAll(async () => {
    client = await connect();
    ({ tools } = await client.listTools());
  });

  afterAll(async () => {
    await client.close();
  });

  it("T-192 AC1 the whole tool list stays within its budget", () => {
    const total = bytes({ tools });
    expect(total, `tools/list is ${total} bytes, the budget is ${MAX_TOTAL_BYTES}. ${HOW_TO_FIX}`).toBeLessThanOrEqual(
      MAX_TOTAL_BYTES,
    );
  });

  it("T-192 AC1 every tool stays within its budget", () => {
    const tooLarge = tools
      .filter((tool) => bytes(tool) > MAX_TOOL_BYTES || (tool.description ?? "").length > MAX_DESCRIPTION_CHARS)
      .map((tool) => `${tool.name}: ${bytes(tool)} bytes, description ${tool.description?.length} characters`);
    expect(
      tooLarge,
      `Over the budget of ${MAX_TOOL_BYTES} bytes per tool or ${MAX_DESCRIPTION_CHARS} characters per description ` +
        `(with the generated "Returns" line). ${HOW_TO_FIX}`,
    ).toEqual([]);
  });

  it("T-192 AC1 no output schemas are listed, every description says what the tool returns", () => {
    for (const tool of tools) {
      expect(tool, tool.name).not.toHaveProperty("outputSchema");
      if (tool.name !== "describe_tool") expect(tool.description, tool.name).toMatch(/\n\nReturns .*\{.*\}\./);
    }
    const description = (name: string): string | undefined => tools.find((tool) => tool.name === name)?.description;
    expect(description("add_instrument_device")).toContain("Returns {device: Device, replacedDeviceId?}.");
    expect(description("add_notes")).toContain("Returns {noteIds: string[]}.");
  });

  it("T-192 AC2 every type named in a Returns line can be looked up", () => {
    for (const tool of tools) {
      const line = /\n\nReturns (.*)/.exec(tool.description ?? "")?.[1] ?? "";
      for (const [, type = ""] of line.matchAll(/: ([A-Z]\w*)/g)) expect(typeDocs, tool.name).toHaveProperty(type);
    }
  });

  it("T-192 AC2 the texts name tools, not commands", async () => {
    const texts = (value: unknown): string[] => {
      if (typeof value !== "object" || value === null) return [];
      return Object.entries(value).flatMap(([key, child]) =>
        typeof child === "string" && ["description", "details"].includes(key) ? [child] : texts(child),
      );
    };
    const answers: unknown[] = [tools.filter((tool) => tool.name !== "describe_tool")];
    for (const { name } of buildTools()) answers.push((await describeTool({ tool: name })).value);
    for (const type of Object.keys(typeDocs)) answers.push((await describeTool({ type })).value);
    const commands = Object.values(commandRegistry).filter((info) => info.mcp);
    const nouns = [...new Set(commands.map((info) => info.name.split(".")[0]))].join("|");
    const names = new RegExp(
      `(?<![\\w."])(${commands.map((info) => info.name.replace(".", "\\.")).join("|")})(?![\\w.]\\w|\\w)`,
    );
    const shorthand = new RegExp(`(?<![\\w."])(${nouns})\\.(\\*|\\w+/\\w)`);
    for (const text of texts(answers)) {
      expect(text).not.toMatch(names);
      if (!text.startsWith("Run several undoable commands")) expect(text).not.toMatch(shorthand);
    }
    expect(tools.find((tool) => tool.name === "get_project")?.description).toContain("list_notes");
  });

  it("T-192 AC2 batch_edit says which commands it takes and how to find their names", () => {
    const { description } = commandRegistry["edit.batch"];
    expect(tools.find((tool) => tool.name === "batch_edit")?.description).toContain(
      `describe_tool {tool} returns it as command (${toolNameForCommand("mixer.setVolume")}: "mixer.setVolume")`,
    );
    const allowed = /Allowed are the undoable commands: (.*?)\. Everything else/.exec(description)?.[1] ?? "";
    const groups = new Map(
      [...allowed.matchAll(/(\w+)\.\*(?: \(not ([^)]*)\))?/g)].map(([, noun = "", not = ""]) => [
        noun,
        not.split(", "),
      ]),
    );
    for (const info of Object.values(commandRegistry)) {
      const [noun = "", verb = ""] = info.name.split(".");
      const listed = allowed.includes(`"${info.name}"`) || groups.get(noun)?.includes(verb) === false;
      // Queries are excluded by "undoable"; the text names some of them where that is not obvious (track.playNote).
      if (info.undoable) expect(listed, info.name).toBe(info.name !== "edit.batch");
      else if (info.mutates) expect(listed, info.name).toBe(false);
    }
  });

  it("T-192 AC2 create_track offers only the kinds it accepts", () => {
    const schema = tools.find((tool) => tool.name === "create_track")?.inputSchema;
    expect(schema?.properties?.["kind"]).toMatchObject({ enum: ["audio", "midi", "return"] });
  });

  it("T-192 AC2 describe_tool returns every tool in full, by tool or command name, without the engine", async () => {
    for (const definition of buildTools()) {
      const { isError, value } = await describeTool({ tool: definition.name });
      expect(isError, definition.name).toBe(false);
      const info = commandRegistry[definition.command as keyof typeof commandRegistry];
      expect(value).toMatchObject({
        name: definition.name,
        command: definition.command,
        inputSchema: definition.inputSchema,
        ...(info.details === undefined ? {} : { details: withToolNames(info.details) }),
      });
      expect(value).toHaveProperty("outputSchema");
      expect(await describeTool({ tool: definition.command })).toEqual({ isError: false, value });
    }
  });

  it("T-192 AC2 every type reference in an answer of describe_tool can be looked up", async () => {
    const references = (value: unknown): string[] =>
      [...JSON.stringify(value).matchAll(/"\$ref":"#\/types\/(\w+)"/g)].map(([, name = ""]) => name);
    const names = new Set(Object.keys(typeDocs));
    for (const { name } of buildTools()) {
      for (const type of references((await describeTool({ tool: name })).value)) expect(names).toContain(type);
    }
    for (const name of names) {
      const { isError, value } = await describeTool({ type: name });
      expect(isError, name).toBe(false);
      expect(value).toHaveProperty(name);
      for (const type of references(value)) expect(names).toContain(type);
    }
  });

  it("T-192 AC2 describe_tool explains wrong arguments", async () => {
    expect(await describeTool({ tool: "nope" })).toMatchObject({
      isError: true,
      value: { error: { code: "not_found" } },
    });
    for (const type of ["constructor", "toString"]) {
      expect(await describeTool({ type })).toMatchObject({ isError: true, value: { error: { code: "not_found" } } });
    }
    const unknownType = await describeTool({ type: "clip" });
    expect(unknownType.isError).toBe(true);
    expect(JSON.stringify(unknownType.value)).toContain("Clip, ClipKind");
    for (const args of [{}, { tool: "get_project", type: "Clip" }, { tool: 1 }]) {
      expect(await describeTool(args)).toMatchObject({ isError: true, value: { error: { code: "invalid_params" } } });
    }
  });

  it("T-192 AC2 a read-only server lists describe_tool and describes only its own tools", async () => {
    const readOnly = await connect(true);
    try {
      const listed = (await readOnly.listTools()).tools.map((tool) => tool.name);
      expect(listed).toContain("describe_tool");
      expect(listed).not.toContain("create_track");
      const args = { name: "describe_tool", arguments: { tool: "create_track" } };
      expect((await readOnly.callTool(args)).isError).toBe(true);
    } finally {
      await readOnly.close();
    }
  });
});
