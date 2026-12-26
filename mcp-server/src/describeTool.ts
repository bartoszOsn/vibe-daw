// T-192: the tool `describe_tool`, answered by this server without the engine.
//
// The tool list has no output schemas (they were 80 % of it) and no `details` of the commands. An agent that needs
// them asks for one tool or one type here. Shared types are described once, as "#/types/<Name>" references.
import type { CallToolResult, Tool } from "@modelcontextprotocol/sdk/types.js";
import { commandRegistry, typeDocs, type CommandName, type JsonSchema } from "@vibe-daw/schema";
import { BATCH_COMMAND, batchEntrySchema, batchResultSchema } from "./batchEdit.js";
import { queuedResultSchema } from "./engineQueue.js";
import { toolResultDoc, trackWithoutClipsSchema } from "./shortResults.js";
import { schemaWithToolNames, withToolNames, type ToolDefinition } from "./tools.js";

export const DESCRIBE_TOOL: Tool = {
  name: "describe_tool",
  description:
    "Look up what the tool list leaves out. {tool} returns one tool in full: description, rare cases (details), input " +
    "schema, result schema and the types of its fields (for a $ref #/types/X ask for type X). {type} returns one type named in a description or result, such as " +
    "Clip, Track or DeviceParameter: every field with its meaning, unit and range. Give exactly one of them. Reads " +
    "nothing from the project and works without the engine.",
  inputSchema: {
    type: "object",
    properties: {
      tool: {
        description: "Tool name (create_midi_clip) or command name (clip.createMidi).",
        type: "string",
        examples: ["create_midi_clip"],
      },
      type: { description: "Type name, case-sensitive.", type: "string", examples: ["Clip"] },
    },
    additionalProperties: false,
  },
  annotations: { readOnlyHint: true },
};

const REFERENCE_PREFIX = "#/types/";

/** The named types as the tools of this server use them (T-208). */
const toolTypeDocs: Readonly<Record<string, JsonSchema>> = {
  ...typeDocs,
  TrackWithoutClips: trackWithoutClipsSchema(typeDocs["Track"] ?? {}),
  BatchCommand: batchEntrySchema(typeDocs["BatchCommand"] ?? {}),
};

/**
 * Adds the types that `node` refers to. Types those refer to in turn stay references for {type}: all of them would
 * be 25 KB for every tool that returns a project.
 */
function collectTypes(node: unknown, types: Record<string, JsonSchema>): void {
  if (typeof node !== "object" || node === null) return;
  for (const [key, value] of Object.entries(node)) {
    if (key === "$ref" && typeof value === "string") {
      const name = value.slice(REFERENCE_PREFIX.length);
      const type = toolTypeDocs[name];
      if (type !== undefined) types[name] = type;
    } else {
      collectTypes(value, types);
    }
  }
}

function result(value: unknown, isError = false): CallToolResult {
  return { ...(isError ? { isError } : {}), content: [{ type: "text", text: JSON.stringify(value) }] };
}

function failure(code: string, message: string): CallToolResult {
  return result({ error: { code, message } }, true);
}

/** Answers a describe_tool call for the tools this server lists. */
export function describe(tools: readonly ToolDefinition[], args: Record<string, unknown> = {}): CallToolResult {
  const { tool: toolName, type: typeName } = args;
  if (typeof toolName === "string" && typeof typeName !== "string") {
    if (toolName === DESCRIBE_TOOL.name) return result(DESCRIBE_TOOL);
    const tool = tools.find((candidate) => candidate.name === toolName || candidate.command === toolName);
    if (!tool) return failure("not_found", `no tool or command "${toolName}" in this server's tool list`);
    const command = tool.command as CommandName;
    const { details } = commandRegistry[command];
    const resultDoc = queuedResultSchema(command, toolResultDoc(command));
    const outputSchema = command === BATCH_COMMAND ? batchResultSchema(resultDoc) : resultDoc;
    const types: Record<string, JsonSchema> = {};
    collectTypes(outputSchema, types);
    return result({
      name: tool.name,
      command,
      description: tool.description,
      ...(details === undefined ? {} : { details: withToolNames(details) }),
      inputSchema: tool.inputSchema,
      outputSchema: schemaWithToolNames(outputSchema),
      types: schemaWithToolNames(types),
    });
  }
  if (typeof typeName === "string" && typeof toolName !== "string") {
    if (!Object.hasOwn(toolTypeDocs, typeName)) {
      return failure("not_found", `no type "${typeName}"; the types are: ${Object.keys(toolTypeDocs).join(", ")}`);
    }
    return result({ [typeName]: schemaWithToolNames(toolTypeDocs[typeName]) });
  }
  return failure("invalid_params", 'give exactly one of "tool" and "type" as a string');
}
