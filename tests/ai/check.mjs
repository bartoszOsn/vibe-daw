#!/usr/bin/env node
// T-037: checks the project state after a real-AI scenario.
//
//   node tests/ai/check.mjs <scenario> [--engine-url <ws-url>] [--save <state.json>] [--json]
//   node tests/ai/check.mjs <scenario> --state <state.json> [--json]
//
// Without --state it reads the state from the running engine ($VIBE_ENGINE_URL or --engine-url) through the
// MCP server in read-only mode (get_project, list_notes of every MIDI clip and list_parameters_device of every
// device), so checking cannot change the project. --save writes that state ({ project, notes }) to a file; --state checks such a file offline.
// Exit codes: 0 = all checks pass, 1 = a check failed, 2 = usage error or the state could not be read.
import { readFileSync, writeFileSync } from "node:fs";
import { parseArgs } from "node:util";
import { checkM1Loop } from "./lib/m1LoopChecker.mjs";
import { checkM2Mix } from "./lib/m2MixChecker.mjs";
import { McpStdioClient, readProjectState, resolveEngineUrl } from "./lib/mcpStdio.mjs";

/** Scenario name (tests/ai/<name>.md) -> checker. */
const CHECKERS = { "m1-loop": checkM1Loop, "m2-mix": checkM2Mix };

const USAGE = `Usage:
  node tests/ai/check.mjs <scenario> [--engine-url <ws-url>] [--save <state.json>] [--json]
  node tests/ai/check.mjs <scenario> --state <state.json> [--json]
Scenarios: ${Object.keys(CHECKERS).join(", ")}`;

async function main() {
  const { values, positionals } = parseArgs({
    allowPositionals: true,
    options: {
      "engine-url": { type: "string" },
      state: { type: "string" },
      save: { type: "string" },
      json: { type: "boolean" },
      help: { type: "boolean", short: "h" },
    },
  });
  const [scenario] = positionals;
  if (values.help || !scenario) {
    process.stdout.write(`${USAGE}\n`);
    return values.help ? 0 : 2;
  }
  const checker = CHECKERS[scenario];
  if (!checker) {
    process.stderr.write(`no checker for scenario "${scenario}"\n${USAGE}\n`);
    return 2;
  }

  let state;
  if (values.state !== undefined) {
    state = JSON.parse(readFileSync(values.state, "utf8"));
  } else {
    const engineUrl = resolveEngineUrl(values["engine-url"]);
    const client = new McpStdioClient({ engineUrl, readOnly: true });
    await client.connect();
    try {
      state = await readProjectState(client);
    } finally {
      await client.close();
    }
  }
  if (values.save !== undefined) writeFileSync(values.save, `${JSON.stringify(state, null, 2)}\n`);

  const result = checker(state);
  if (values.json) {
    process.stdout.write(`${JSON.stringify(result, null, 2)}\n`);
  } else {
    process.stdout.write(`Checker ${scenario}:\n`);
    for (const check of result.checks)
      process.stdout.write(`  ${check.ok ? "PASS" : "FAIL"}  ${check.name}  -- ${check.detail}\n`);
    process.stdout.write(`Result: ${result.ok ? "PASS" : "FAIL"}\n`);
  }
  return result.ok ? 0 : 1;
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
    process.stderr.write(`check: ${error instanceof Error ? error.message : String(error)}\n`);
    process.exitCode = 2;
  },
);
