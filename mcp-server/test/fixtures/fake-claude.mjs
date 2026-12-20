#!/usr/bin/env node
// T-037: stand-in for the `claude` CLI in the harness test (aiHarness.integration.test.ts), so
// tests/ai/run-scenario.sh can be tested without an AI subscription. It checks the arguments the harness
// passes, reads the prompt from stdin, connects to the MCP server from the --mcp-config file and builds the
// m1-loop through MCP tools (tempo from $FAKE_CLAUDE_TEMPO, default 100), then prints a stream-json result.
// T-058: for the m2-mix prompt it applies the expected mix edits to the prepared project instead
// ($FAKE_CLAUDE_M2=none: changes nothing, so the checker sees the unchanged prepared project).
import { readFileSync } from "node:fs";
import { relative, isAbsolute } from "node:path";
import { McpStdioClient, repoRoot } from "../../../tests/ai/lib/mcpStdio.mjs";

function fail(message) {
  process.stderr.write(`fake-claude: ${message}\n`);
  process.exit(3);
}

const args = process.argv.slice(2);
const valueOf = (flag) => {
  const index = args.indexOf(flag);
  return index < 0 ? undefined : args[index + 1];
};
for (const flag of ["-p", "--strict-mcp-config", "--verbose"]) if (!args.includes(flag)) fail(`missing ${flag}`);
if (valueOf("--allowedTools") !== "mcp__vibe-daw") fail("--allowedTools must be mcp__vibe-daw");
if (valueOf("--output-format") !== "stream-json") fail("--output-format must be stream-json");
// Isolation from this repository (review T-037 #1, #2): no project/local settings, no built-in tools, and a
// working directory outside the repo, so its CLAUDE.md is not loaded.
if (valueOf("--setting-sources") !== "user") fail("--setting-sources must be user");
if (!args.includes("--tools=")) fail("missing --tools= (no built-in tools)");
const fromRepo = relative(repoRoot, process.cwd());
if (fromRepo === "" || (!fromRepo.startsWith("..") && !isAbsolute(fromRepo)))
  fail(`working directory ${process.cwd()} is inside the repository ${repoRoot}`);
const prompt = readFileSync(0, "utf8");
const scenario = prompt.includes("4-bar loop at 100 BPM")
  ? "m1-loop"
  : prompt.includes("Make the chords sit behind the drums")
    ? "m2-mix"
    : fail(`unexpected prompt: ${prompt}`);
const config = JSON.parse(readFileSync(valueOf("--mcp-config") ?? fail("missing --mcp-config"), "utf8"));
const server = config.mcpServers?.["vibe-daw"];
if (!server || Object.keys(config.mcpServers).length !== 1) fail("config must contain only vibe-daw");
if (server.command !== "node" || !String(server.args?.[0]).endsWith("main.js")) fail("unexpected server command");
const engineUrl = server.env?.VIBE_ENGINE_URL ?? fail("no VIBE_ENGINE_URL in the config");

const client = new McpStdioClient({ engineUrl });
await client.connect();
const call = (name, callArgs) => client.callToolOrThrow(name, callArgs);

/** m2-mix: the edits the prompt asks for, on the prepared project's "Chords" track. */
async function mixChords() {
  const project = await call("get_project");
  const chords = project.tracks.find((track) => track.name === "Chords") ?? fail("no Chords track");
  await call("set_volume_mixer", { trackId: chords.id, volumeDb: -6 });
  await call("set_pan_mixer", { trackId: chords.id, pan: -0.25 });
  const { track: reverbReturn } = await call("create_track", { kind: "return", name: "Reverb" });
  await call("add_effect_device", { trackId: reverbReturn.id, pluginId: "reverb" });
  await call("add_send", { trackId: chords.id, returnTrackId: reverbReturn.id, levelDb: -10 });
  const { device: eq } = await call("add_effect_device", { trackId: chords.id, pluginId: "eq" });
  await call("set_parameter_device", { deviceId: eq.id, parameterId: "lowShelfFreq", value: 200 });
  await call("set_parameter_device", { deviceId: eq.id, parameterId: "lowShelfGain", value: -12 });
}

/** m1-loop: the tempo and the two tracks of the loop. */
async function buildLoop() {
  await call("set_tempo_transport", {
    tempoBpm: Number(process.env.FAKE_CLAUDE_TEMPO ?? 100),
  });
  const chords = [
    [60, 64, 67],
    [57, 60, 64],
    [53, 57, 60],
    [55, 59, 62],
  ];
  const bass = [36, 33, 29, 31];
  for (const [name, notes] of [
    ["Chords", chords.flatMap((chord, bar) => chord.map((pitch) => ({ pitch, start: bar * 4, length: 4 })))],
    ["Bass", bass.map((pitch, bar) => ({ pitch, start: bar * 4, length: 4 }))],
  ]) {
    const { track } = await call("create_track", { kind: "midi", name });
    await call("add_instrument_device", { trackId: track.id });
    const { clip } = await call("create_midi_clip", {
      trackId: track.id,
      start: 0,
      length: 16,
    });
    await call("add_notes", { clipId: clip.id, notes });
  }
}

let answer;
if (scenario === "m2-mix") {
  if (process.env.FAKE_CLAUDE_M2 !== "none") await mixChords();
  answer = "Mixed the chords.";
} else {
  await buildLoop();
  answer = "Created Chords and Bass.";
}
await client.close();
process.stdout.write(`${JSON.stringify({ type: "system", subtype: "init" })}\n`);
process.stdout.write(`${JSON.stringify({ type: "result", subtype: "success", result: answer })}\n`);
