#!/usr/bin/env node
// T-058: prepares the starting project of a real-AI scenario in a running engine.
//
//   node tests/ai/setup.mjs <scenario> --dir <dir> [--engine-url <ws-url>]
//
// Scenarios without a prepared project (e.g. m1-loop, which starts from the engine's empty project) do nothing
// and exit 0. Otherwise the scenario's setup builds the project only through MCP tools (the same command layer
// the agent uses; files such as generated samples and the saved project folder go to <dir>) and the script
// prints one line per created track. Engine: --engine-url, else $VIBE_ENGINE_URL, else ws://127.0.0.1:7653.
// Exit codes: 0 = done (or nothing to do), 2 = usage error or the setup failed.
import { mkdirSync } from "node:fs";
import { resolve } from "node:path";
import { parseArgs } from "node:util";
import { prepareM2Mix } from "./lib/m2MixProject.mjs";
import { prepareM3Listen } from "./lib/m3ListenProject.mjs";
import { prepareM4Versions } from "./lib/m4VersionsProject.mjs";
import { McpStdioClient, resolveEngineUrl } from "./lib/mcpStdio.mjs";

/** Scenario name (tests/ai/<name>.md) -> setup(client, dir). Scenarios not listed start from an empty project. */
const SETUPS = { "m2-mix": prepareM2Mix, "m3-listen": prepareM3Listen, "m4-versions": prepareM4Versions };

const USAGE = `Usage: node tests/ai/setup.mjs <scenario> --dir <dir> [--engine-url <ws-url>]
Scenarios with a prepared project: ${Object.keys(SETUPS).join(", ")}`;

async function main() {
  const { values, positionals } = parseArgs({
    allowPositionals: true,
    options: {
      "engine-url": { type: "string" },
      dir: { type: "string" },
      help: { type: "boolean", short: "h" },
    },
  });
  const [scenario] = positionals;
  if (values.help || !scenario) {
    process.stdout.write(`${USAGE}\n`);
    return values.help ? 0 : 2;
  }
  const setup = SETUPS[scenario];
  if (!setup) {
    process.stdout.write(`[setup] ${scenario}: no prepared project (starts from the empty project)\n`);
    return 0;
  }
  if (values.dir === undefined) {
    process.stderr.write(`--dir is required for ${scenario}\n${USAGE}\n`);
    return 2;
  }
  const dir = resolve(values.dir);
  mkdirSync(dir, { recursive: true });
  const client = new McpStdioClient({ engineUrl: resolveEngineUrl(values["engine-url"]) });
  await client.connect();
  try {
    const tracks = await setup(client, dir);
    for (const [key, id] of Object.entries(tracks)) process.stdout.write(`[setup] ${scenario}: ${key} = ${id}\n`);
  } finally {
    await client.close();
  }
  process.stdout.write(`[setup] ${scenario}: prepared project ready (files in ${dir})\n`);
  return 0;
}

main().then(
  (code) => {
    process.exitCode = code;
  },
  (error) => {
    process.stderr.write(`setup: ${error instanceof Error ? error.message : String(error)}\n`);
    process.exitCode = 2;
  },
);
