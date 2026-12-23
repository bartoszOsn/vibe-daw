#!/usr/bin/env node
// T-037: checks the project state after a real-AI scenario.
//
//   node tests/ai/check.mjs <scenario> [--engine-url <ws-url>] [--save <state.json>] [--json]
//                           [--transcript <file>] [--baseline <file>]
//   node tests/ai/check.mjs <scenario> --state <state.json> [--json] [--transcript <file>] [--baseline <file>]
//
// Without --state it reads the state from the running engine ($VIBE_ENGINE_URL or --engine-url) through the
// MCP server in read-only mode (get_project, list_notes of every MIDI clip and list_parameters_device of every
// device), so checking cannot change the project. --save writes that state ({ project, notes }) to a file; --state checks such a file offline.
// T-068: scenarios in COLLECTORS read more from the engine (m3-listen: analyze_audio of every track, also
// read-only). --transcript <file> adds the agent's tool calls (`toolCalls`, lib/toolCalls.mjs: a claude
// stream-json transcript or the bridge's call log) and --baseline <file> the prepared project's measurement
// (`baseline`, written by setup.mjs); both replace the values of a --state file and are saved with --save.
// T-088: the baseline is read before the collectors run, so they can use it (m4-versions: the export path).
// Exit codes: 0 = all checks pass, 1 = a check failed, 2 = usage error or the state could not be read.
import { existsSync, readFileSync, writeFileSync } from "node:fs";
import { parseArgs } from "node:util";
import { checkM1Loop } from "./lib/m1LoopChecker.mjs";
import { checkM2Mix } from "./lib/m2MixChecker.mjs";
import { checkM3Listen } from "./lib/m3ListenChecker.mjs";
import { measureTracks } from "./lib/m3ListenProject.mjs";
import { checkM4Versions } from "./lib/m4VersionsChecker.mjs";
import { collectM4Versions } from "./lib/m4VersionsProject.mjs";
import { McpStdioClient, readProjectState, resolveEngineUrl } from "./lib/mcpStdio.mjs";
import { parseToolCalls } from "./lib/toolCalls.mjs";

/** Scenario name (tests/ai/<name>.md) -> checker. */
const CHECKERS = {
  "m1-loop": checkM1Loop,
  "m2-mix": checkM2Mix,
  "m3-listen": checkM3Listen,
  "m4-versions": checkM4Versions,
};
/** Scenario name -> async (client, state) => extra state fields read from the engine (read-only). */
const COLLECTORS = {
  "m3-listen": async (client, state) => ({ analysis: await measureTracks(client, state.project) }),
  // T-088: versions, diffs, volume automation points and the exported MP3 (path from the baseline).
  "m4-versions": collectM4Versions,
};

const USAGE = `Usage:
  node tests/ai/check.mjs <scenario> [--engine-url <ws-url>] [--save <state.json>] [--json]
  node tests/ai/check.mjs <scenario> --state <state.json> [--json]
Options for every form: --transcript <transcript.jsonl | bridge call log>, --baseline <setup baseline.json>
Scenarios: ${Object.keys(CHECKERS).join(", ")}`;

async function main() {
  const { values, positionals } = parseArgs({
    allowPositionals: true,
    options: {
      "engine-url": { type: "string" },
      state: { type: "string" },
      save: { type: "string" },
      transcript: { type: "string" },
      baseline: { type: "string" },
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

  const baseline = values.baseline === undefined ? undefined : JSON.parse(readFileSync(values.baseline, "utf8"));
  let state;
  if (values.state !== undefined) {
    state = JSON.parse(readFileSync(values.state, "utf8"));
  } else {
    const engineUrl = resolveEngineUrl(values["engine-url"]);
    const client = new McpStdioClient({ engineUrl, readOnly: true });
    await client.connect();
    try {
      state = await readProjectState(client);
      if (baseline !== undefined) state.baseline = baseline;
      const collect = COLLECTORS[scenario];
      if (collect) state = { ...state, ...(await collect(client, state)) };
    } finally {
      await client.close();
    }
  }
  if (values.transcript !== undefined) {
    // A bridge call log does not exist until the agent's first call: a missing file means no tool calls.
    if (!existsSync(values.transcript))
      process.stderr.write(`check: no transcript ${values.transcript} (no tool calls)\n`);
    state.toolCalls = existsSync(values.transcript) ? parseToolCalls(readFileSync(values.transcript, "utf8")) : [];
  }
  if (baseline !== undefined) state.baseline = baseline;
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
