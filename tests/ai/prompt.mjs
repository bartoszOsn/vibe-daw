#!/usr/bin/env node
// T-037: prints the prompt of a real-AI scenario (the "## Prompt" section of tests/ai/<name>.md).
//
//   node tests/ai/prompt.mjs <scenario>            # the prompt as sent by run-scenario.sh (native MCP)
//   node tests/ai/prompt.mjs <scenario> --bridge   # plus instructions for an agent without native MCP,
//                                                  # which calls the tools through tests/ai/mcp-call.mjs
//                                                  # ($VIBE_ENGINE_URL and $VIBE_AI_CALL_LOG are inlined)
//   node tests/ai/prompt.mjs <scenario> --setup-dir <dir>   # T-088: fills in {{setupDir}} (the folder of the
//                                                  # prepared project, setup.mjs --dir), e.g. a requested export
//                                                  # path; required by prompts that contain {{setupDir}}
import { existsSync, readFileSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { parseArgs } from "node:util";

const here = dirname(fileURLToPath(import.meta.url));

/** Text between the "## Prompt" heading and the next "## " heading, trimmed. */
function extractPrompt(markdown) {
  const lines = markdown.split(/\r?\n/);
  const start = lines.findIndex((line) => line.trim() === "## Prompt");
  if (start < 0) throw new Error('no "## Prompt" section');
  const rest = lines.slice(start + 1);
  const end = rest.findIndex((line) => line.startsWith("## "));
  const prompt = (end < 0 ? rest : rest.slice(0, end)).join("\n").trim();
  if (prompt === "") throw new Error('empty "## Prompt" section');
  return prompt;
}

/** T-088: `{{setupDir}}` followed by `/a/b` segments, replaced by the native absolute path (path.join). */
const SETUP_DIR_PLACEHOLDER = /\{\{setupDir\}\}((?:\/[\w.-]+)*)/g;

/** The prompt with {{setupDir}} filled in; throws if the prompt needs it and `setupDir` is not given. */
function fillPrompt(prompt, setupDir) {
  if (!prompt.includes("{{setupDir}}")) return prompt;
  if (setupDir === undefined) throw new Error("this prompt needs --setup-dir <dir> (the setup.mjs --dir folder)");
  return prompt.replace(SETUP_DIR_PLACEHOLDER, (_, rest) =>
    join(resolve(setupDir), ...rest.split("/").filter(Boolean)),
  );
}

/** `text` as one POSIX shell word (single-quoted unless it is plain). */
function shellQuote(text) {
  return /^[\w@%+=:,./-]+$/.test(text) ? text : `'${text.replaceAll("'", "'\\''")}'`;
}

/** Instructions for an agent without native MCP. Commands use absolute paths and the engine URL, because
 * an agent's shell may not keep environment variables or the working directory between commands. */
function bridgeNote() {
  const url = process.env.VIBE_ENGINE_URL;
  // T-068: the bridge's call log (the tool-call transcript a checker may read) is inlined like the URL.
  const log = process.env.VIBE_AI_CALL_LOG;
  const call = `${url ? `VIBE_ENGINE_URL=${url} ` : ""}${log ? `VIBE_AI_CALL_LOG=${shellQuote(log)} ` : ""}node ${join(here, "mcp-call.mjs")}`;
  return `
---
How to reach the tools: you have no native MCP connection, so call the vibe-daw MCP tools through this
shell bridge${url ? "" : " (set VIBE_ENGINE_URL to the engine URL first)"}:

  ${call} --list                     # list the tools
  ${call} --describe <tool>          # description and input schema of one tool
  ${call} <tool> '<json arguments>'  # call a tool; prints the JSON result

Exit code 1 means the tool returned an error (printed as JSON). Use only this bridge to change the project:
do not edit files, start or stop the engine, or run other programs against it. Do not read or search any
other files of the repository that contains this bridge (in particular nothing under tests/ai/ besides
running mcp-call.mjs): solve the task from the request and the tool descriptions alone.`;
}

function main() {
  const { values, positionals } = parseArgs({
    allowPositionals: true,
    options: { bridge: { type: "boolean" }, "setup-dir": { type: "string" } },
  });
  const [name] = positionals;
  if (!name) {
    process.stderr.write("Usage: node tests/ai/prompt.mjs <scenario> [--bridge] [--setup-dir <dir>]\n");
    return 2;
  }
  const file = join(here, `${name}.md`);
  if (!existsSync(file)) {
    process.stderr.write(`no scenario file ${file}\n`);
    return 2;
  }
  const prompt = fillPrompt(extractPrompt(readFileSync(file, "utf8")), values["setup-dir"]);
  process.stdout.write(`${prompt}\n${values.bridge ? `${bridgeNote()}\n` : ""}`);
  return 0;
}

try {
  process.exitCode = main();
} catch (error) {
  process.stderr.write(`prompt: ${error instanceof Error ? error.message : String(error)}\n`);
  process.exitCode = 2;
}
