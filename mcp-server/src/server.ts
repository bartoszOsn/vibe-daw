// The MCP server: tools/list from the schema registry, tools/call forwarded to the engine as JSON-RPC.
//
// Uses the SDK's low-level `Server` (not `McpServer`) on purpose: our tool schemas are plain JSON Schema
// generated from schema/, while McpServer.registerTool expects Zod schemas.
// The SDK marks the low-level Server deprecated for simple cases (hence the inline no-deprecated
// exceptions below); we need it for JSON Schema tools.
import { Server } from "@modelcontextprotocol/sdk/server/index.js";
import {
  CallToolRequestSchema,
  ErrorCode,
  ListToolsRequestSchema,
  McpError,
  type CallToolResult,
  type Tool,
} from "@modelcontextprotocol/sdk/types.js";
import { spectrogramImageParams, spectrogramImageResult } from "./analysisTools.js";
import { ArgumentError } from "./argumentError.js";
import { BATCH_COMMAND, batchParams, batchResult } from "./batchEdit.js";
import {
  EngineBusyError,
  EngineConnectionError,
  EngineExitedError,
  EngineRpcError,
  EngineTimeoutError,
  NotSentError,
  type CallTimes,
  type CommandTransport,
} from "./engineClient.js";
import { DESCRIBE_TOOL, describe } from "./describeTool.js";
import { EngineQueue, type CallInfo, type QueueLimits } from "./engineQueue.js";
import { filterTracks, shortResult, splitTrackFilter, TRACK_FILTER_COMMANDS } from "./shortResults.js";
import { buildTools, type ToolDefinition } from "./tools.js";

export const SERVER_NAME = "vibe-daw";
export const SERVER_VERSION = "0.1.0";

export type { CommandTransport } from "./engineClient.js";

/** T-192: how to read the descriptions, and where the parts left out of the tool list are. */
const NAMES_AND_TYPES =
  'error messages name it by its command name ("track.create" is create_track). ' +
  "Descriptions end with the fields returned; describe_tool explains the fields of a type such as Clip or Track, or a tool in " +
  "full. ";

const OVERVIEW =
  "Use get_project to see the current project (tempo, time signature, tracks); clips: false keeps it short.";

/** T-209: what an agent that sends several calls at once has to know. */
const ORDER =
  " Analyses, auditions, renders and exports run one at a time and can take up to a minute each. One that waits also " +
  "gets the changes sent after it, so wait for the results before you change what they measure. A call that opens " +
  "another project or version waits for those sent before it to begin. What you send after it waits for its answer " +
  "(only stop_transport and pause_transport do not), and is not sent if it fails (not_sent).";

const INSTRUCTIONS =
  "Controls the Vibe DAW music production app (Arrangement View). Every tool is one engine command; " +
  NAMES_AND_TYPES +
  "state-changing tools are undoable with undo_edit unless their description says otherwise. " +
  OVERVIEW +
  ORDER;

const READ_ONLY_INSTRUCTIONS =
  "Reads the Vibe DAW music production app (Arrangement View) in read-only mode: the user allowed " +
  "questions and analysis only, so there are no tools that change the project, files, devices or transport. " +
  "Every tool is one engine command; " +
  NAMES_AND_TYPES +
  OVERVIEW +
  " Analyses and auditions run one at a time and can take up to a minute each.";

export interface McpServerOptions {
  /** T-024 `--read-only`: describes the server as read-only (the tool list is filtered by buildTools). */
  readOnly?: boolean;
  /** Time limits of analyses, renders and exports (T-209), for tests. */
  queueLimits?: Partial<QueueLimits>;
}

function errorResult(payload: Record<string, unknown>): CallToolResult {
  return { isError: true, content: [{ type: "text", text: JSON.stringify({ error: payload }) }] };
}

function timeResult(
  code: string,
  { message, data }: { message: string; data?: CallTimes | undefined },
): CallToolResult {
  return errorResult({ code, message, ...(data ? { data } : {}) });
}

/**
 * Removes properties whose value is null. LLM clients sometimes send null for optional arguments; the
 * engine treats an optional null as absent too (ADR-013), this just keeps the forwarded request clean.
 * A null is kept where the schema says that it means something (track.move parentId: no group, T-123).
 */
function withoutNulls(tool: ToolDefinition, args: Record<string, unknown>): Record<string, unknown> {
  const properties = (tool.inputSchema["properties"] ?? {}) as Record<string, { type?: unknown } | undefined>;
  const isNullable = (key: string): boolean => {
    const type = properties[key]?.type;
    return Array.isArray(type) && type.includes("null");
  };
  return Object.fromEntries(Object.entries(args).filter(([key, value]) => value !== null || isNullable(key)));
}

interface EngineCall {
  params: Record<string, unknown>;
  /** Makes the tool's result of the engine's. */
  shape: (result: unknown) => unknown;
}

let allTools: ToolDefinition[] | undefined;

/** Translates the arguments of a tool call for the engine. Also used for each entry of a batch (T-208). */
function engineCall(tool: ToolDefinition, args: Record<string, unknown>): EngineCall {
  const given = withoutNulls(tool, args);
  if (tool.spectrogramImage === true) return { params: spectrogramImageParams(given), shape: (result) => result };
  if (TRACK_FILTER_COMMANDS.has(tool.command)) {
    const { filter, params } = splitTrackFilter(given);
    return { params, shape: (result) => filterTracks(result, filter) };
  }
  if (tool.command === BATCH_COMMAND) {
    allTools ??= buildTools();
    const { params, ids } = batchParams(given, allTools, (entry, entryArgs) => engineCall(entry, entryArgs).params);
    return { params, shape: (result) => batchResult(result, params, ids) };
  }
  return { params: given, shape: (result) => shortResult(tool.command, result) };
}

export async function callTool(
  engine: CommandTransport,
  tool: ToolDefinition,
  args: Record<string, unknown> | undefined,
): Promise<CallToolResult> {
  let result: unknown;
  try {
    const { params, shape } = engineCall(tool, args ?? {});
    result = shape(await engine.request(tool.command, params));
  } catch (error) {
    if (error instanceof ArgumentError)
      return errorResult({ code: error.code, message: error.message, data: error.data });
    if (error instanceof EngineRpcError) {
      // Engine errors (invalid params, track_not_found, ...) are tool errors the model can react to.
      const payload: Record<string, unknown> = { code: error.code ?? error.rpcCode, message: error.message };
      if (error.data !== undefined) payload["data"] = error.data;
      return errorResult(payload);
    }
    if (error instanceof EngineExitedError)
      return errorResult({
        code: "engine_exited",
        message: error.message,
        data: { exitCode: error.exitCode, signal: error.signal },
      });
    if (error instanceof EngineTimeoutError) return timeResult("engine_timeout", error);
    if (error instanceof EngineBusyError) return timeResult("engine_busy", error);
    if (error instanceof NotSentError) return timeResult("not_sent", error);
    if (error instanceof EngineConnectionError)
      return errorResult({ code: "engine_unavailable", message: error.message });
    throw error;
  }
  if (tool.spectrogramImage === true) return spectrogramImageResult(result);
  const content: CallToolResult["content"] = [{ type: "text", text: JSON.stringify(result) }];
  if (tool.outputSchema && typeof result === "object" && result !== null && !Array.isArray(result)) {
    return { content, structuredContent: result as Record<string, unknown> };
  }
  return { content };
}

/** The `tools` of a tools/list answer. Output schemas are left out on purpose (T-192, see ToolDefinition). */
export function listedTools(tools: readonly ToolDefinition[]): Tool[] {
  return [
    ...tools.map(({ name, description, inputSchema, annotations }) => ({
      name,
      description,
      inputSchema: inputSchema,
      annotations,
    })),
    DESCRIBE_TOOL,
  ];
}

export function createMcpServer(
  engine: CommandTransport,
  tools: ToolDefinition[] = buildTools(),
  options: McpServerOptions = {},
  // eslint-disable-next-line @typescript-eslint/no-deprecated -- low-level Server on purpose, see top of file
): Server {
  const byName = new Map(tools.map((tool) => [tool.name, tool]));
  const queue = new EngineQueue(engine, options.queueLimits);
  // eslint-disable-next-line @typescript-eslint/no-deprecated -- low-level Server on purpose, see top of file
  const server = new Server(
    { name: SERVER_NAME, version: SERVER_VERSION },
    { capabilities: { tools: {} }, instructions: options.readOnly === true ? READ_ONLY_INSTRUCTIONS : INSTRUCTIONS },
  );

  server.setRequestHandler(ListToolsRequestSchema, () => ({ tools: listedTools(tools) }));

  server.setRequestHandler(CallToolRequestSchema, async (request, extra) => {
    if (request.params.name === DESCRIBE_TOOL.name) return describe(tools, request.params.arguments);
    const tool = byName.get(request.params.name);
    // Unknown tool = protocol error (MCP spec, "Error Handling": JSON-RPC -32602).
    if (!tool) throw new McpError(ErrorCode.InvalidParams, `unknown tool: ${request.params.name}`);
    const info: CallInfo = { tool: tool.name, mutates: !tool.annotations.readOnlyHint, signal: extra.signal };
    const progressToken = extra._meta?.progressToken;
    if (progressToken !== undefined) {
      let progress = 0;
      info.progress = (message) => {
        const params = { progressToken, progress: ++progress, message };
        // It fails only if the connection is closed, and then nobody waits for it.
        extra.sendNotification({ method: "notifications/progress", params }).catch(() => undefined);
      };
    }
    const queued: CommandTransport = { request: (command, params) => queue.request(command, params, info) };
    return callTool(queued, tool, request.params.arguments);
  });

  return server;
}
