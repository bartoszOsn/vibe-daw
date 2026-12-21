#!/usr/bin/env node
// T-037: shell bridge to the Vibe DAW MCP server, for AI agents without native MCP support.
//
//   node tests/ai/mcp-call.mjs --list               # tool names + one-line descriptions
//   node tests/ai/mcp-call.mjs --list --json        # full tool list (name, description, inputSchema) as JSON
//   node tests/ai/mcp-call.mjs --describe <tool>    # one tool (description + inputSchema) as JSON
//   node tests/ai/mcp-call.mjs <tool> ['<json args>']   # call a tool, print its result as JSON
//   node tests/ai/mcp-call.mjs <tool> -              # read the JSON args from stdin
//
// Every invocation starts mcp-server/dist/main.js, connects it to the running engine at $VIBE_ENGINE_URL
// (or --engine-url <url>; default ws://127.0.0.1:7653) and calls the tool through MCP, exactly like an MCP
// client would. The engine keeps the project between invocations.
//
// T-068: with --log <file> or $VIBE_AI_CALL_LOG every tool call (not --list/--describe) is appended to that file
// as one JSON line {"type":"bridge_call","tool","args","isError","time"}, the bridge flow's tool-call transcript
// that checkers read (tests/ai/lib/toolCalls.mjs, `check.mjs --transcript <file>`).
//
// Exit codes: 0 = success, 1 = the tool returned an error (printed as JSON on stdout; an unreachable engine
// is such a tool error: "engine_unavailable"), 2 = usage error or the bridge itself failed, e.g. the MCP
// server could not be built or started (message on stderr). --list and --describe do not need the engine.
import { appendFileSync, readFileSync } from "node:fs";
import { parseArgs } from "node:util";
import { McpStdioClient, resolveEngineUrl } from "./lib/mcpStdio.mjs";
import { bridgeCallLine } from "./lib/toolCalls.mjs";

const USAGE = `Usage:
  node tests/ai/mcp-call.mjs [--engine-url <ws-url>] --list [--json]
  node tests/ai/mcp-call.mjs [--engine-url <ws-url>] --describe <tool>
  node tests/ai/mcp-call.mjs [--engine-url <ws-url>] [--read-only] [--log <file>] <tool> ['<json args>' | -]

Engine URL: --engine-url, else $VIBE_ENGINE_URL, else ws://127.0.0.1:7653.
Call log: --log, else $VIBE_AI_CALL_LOG (one JSON line appended per tool call); none if neither is set.
Exit codes: 0 ok, 1 tool error incl. engine_unavailable (JSON on stdout), 2 usage/bridge failure.`;

/** First sentence of a description, at most 160 characters (use --describe for the full text). */
function firstLine(text) {
  const sentence = (text ?? "").split(/(?<=\.)\s/)[0] ?? "";
  return sentence.length > 160 ? `${sentence.slice(0, 157)}...` : sentence;
}

async function main() {
  const { values, positionals } = parseArgs({
    allowPositionals: true,
    options: {
      "engine-url": { type: "string" },
      list: { type: "boolean" },
      json: { type: "boolean" },
      describe: { type: "string" },
      "read-only": { type: "boolean" },
      log: { type: "string" },
      verbose: { type: "boolean" },
      help: { type: "boolean", short: "h" },
    },
  });
  if (values.help) {
    process.stdout.write(`${USAGE}\n`);
    return 0;
  }
  const [tool, rawArgs] = positionals;
  if (!values.list && values.describe === undefined && !tool) {
    process.stderr.write(`${USAGE}\n`);
    return 2;
  }

  let args = {};
  if (tool && rawArgs !== undefined) {
    const text = rawArgs === "-" ? readFileSync(0, "utf8") : rawArgs;
    try {
      args = text.trim() === "" ? {} : JSON.parse(text);
    } catch (error) {
      process.stderr.write(`invalid JSON args: ${error.message}\n`);
      return 2;
    }
    if (args === null || typeof args !== "object" || Array.isArray(args)) {
      process.stderr.write('JSON args must be an object, e.g. \'{"kind":"midi"}\'\n');
      return 2;
    }
  }

  const client = new McpStdioClient({
    engineUrl: resolveEngineUrl(values["engine-url"]),
    readOnly: values["read-only"] === true,
    verbose: values.verbose === true,
  });
  await client.connect();
  try {
    if (values.list || values.describe !== undefined) {
      const tools = await client.listTools();
      if (values.describe !== undefined) {
        const found = tools.find((t) => t.name === values.describe);
        if (!found) {
          process.stderr.write(`unknown tool ${values.describe}; see --list\n`);
          return 2;
        }
        process.stdout.write(`${JSON.stringify(found, null, 2)}\n`);
      } else if (values.json) {
        process.stdout.write(`${JSON.stringify(tools, null, 2)}\n`);
      } else {
        for (const t of tools) process.stdout.write(`${t.name}  ${firstLine(t.description)}\n`);
      }
      return 0;
    }
    const { isError, value } = await client.callTool(tool, args);
    const log = values.log ?? process.env.VIBE_AI_CALL_LOG;
    if (log) appendFileSync(log, `${bridgeCallLine(tool, args, isError)}\n`);
    process.stdout.write(`${typeof value === "string" ? value : JSON.stringify(value, null, 2)}\n`);
    return isError ? 1 : 0;
  } finally {
    await client.close();
  }
}

// Output piped into e.g. `head`: a closed stdout is not an error.
process.stdout.on("error", (error) => {
  if (error.code === "EPIPE") process.exit(process.exitCode ?? 0);
  throw error;
});

main().then(
  (code) => {
    process.exitCode = code;
  },
  (error) => {
    process.stderr.write(`mcp-call: ${error instanceof Error ? error.message : String(error)}\n`);
    process.exitCode = 2;
  },
);
