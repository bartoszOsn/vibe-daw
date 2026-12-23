#!/usr/bin/env node
// T-037: stand-in for the `claude` CLI in the harness test (aiHarness.integration.test.ts), so
// tests/ai/run-scenario.sh can be tested without an AI subscription. It checks the arguments the harness
// passes, reads the prompt from stdin, connects to the MCP server from the --mcp-config file and builds the
// m1-loop through MCP tools (tempo from $FAKE_CLAUDE_TEMPO, default 100), then prints a stream-json result.
// T-058: for the m2-mix prompt it applies the expected mix edits to the prepared project instead
// ($FAKE_CLAUDE_M2=none: changes nothing, so the checker sees the unchanged prepared project).
// T-068: for the m3-listen prompt it measures every track with analyze_audio and lowers the loudest one by 10 dB
// ($FAKE_CLAUDE_M3=none: listens but changes nothing; =blind: lowers the same track without any analysis call).
// T-088: for the m4-versions prompt it saves "before", adds a volume rise on Chords over beats 24-32, saves
// "after", diffs both and exports the MP3 to the path in the prompt ($FAKE_CLAUDE_M4=no-after: does all but
// saving "after"; =192: exports at 192 kbps).
// Every tool call and result is written to the stream-json output like Claude Code does (assistant tool_use /
// user tool_result events), so the checker can read the tool calls from the transcript.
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
    : prompt.includes("Listen to the mix and fix the most obvious problem")
      ? "m3-listen"
      : prompt.includes('Save the current state as a version named "before"')
        ? "m4-versions"
        : fail(`unexpected prompt: ${prompt}`);
const config = JSON.parse(readFileSync(valueOf("--mcp-config") ?? fail("missing --mcp-config"), "utf8"));
const server = config.mcpServers?.["vibe-daw"];
if (!server || Object.keys(config.mcpServers).length !== 1) fail("config must contain only vibe-daw");
if (server.command !== "node" || !String(server.args?.[0]).endsWith("main.js")) fail("unexpected server command");
const engineUrl = server.env?.VIBE_ENGINE_URL ?? fail("no VIBE_ENGINE_URL in the config");

const client = new McpStdioClient({ engineUrl });
await client.connect();
const events = [{ type: "system", subtype: "init" }];
let nextUseId = 1;
/** Calls a tool like Claude Code would and records the tool_use / tool_result events of the transcript. */
async function call(name, callArgs = {}) {
  const id = `toolu_fake_${nextUseId++}`;
  events.push({
    type: "assistant",
    message: {
      role: "assistant",
      content: [{ type: "tool_use", id, name: `mcp__vibe-daw__${name}`, input: callArgs }],
    },
  });
  const { isError, value } = await client.callTool(name, callArgs);
  events.push({
    type: "user",
    message: {
      role: "user",
      content: [{ type: "tool_result", tool_use_id: id, is_error: isError, content: JSON.stringify(value) }],
    },
  });
  if (isError) fail(`${name} failed: ${JSON.stringify(value)}`);
  return value;
}

/** m3-listen: find the loudest track by ear (analyze_audio) and pull its fader down 10 dB. */
async function fixLoudestTrack(mode) {
  const project = await call("get_project");
  const tracks = project.tracks.filter((track) => track.kind !== "return");
  let loudest = tracks.find((track) => track.name === "Keys") ?? fail("no Keys track");
  if (mode !== "blind") {
    let loudestLufs = -Infinity;
    for (const track of tracks) {
      const result = await call("analyze_audio", { target: "tracks", trackIds: [track.id], spectrogram: false });
      if (result.levels.integratedLufs > loudestLufs) [loudest, loudestLufs] = [track, result.levels.integratedLufs];
    }
  }
  if (mode !== "none") await call("set_volume_mixer", { trackId: loudest.id, volumeDb: loudest.volumeDb - 10 });
}

/** m4-versions: before, a volume rise in the last 2 bars of the chorus, after, compare, export. */
async function versionAndExport(mode) {
  const exportPath = /^(\S+after\.mp3)$/m.exec(prompt)?.[1] ?? fail("no export path in the prompt");
  const project = await call("get_project");
  const chords = project.tracks.find((track) => track.name === "Chords") ?? fail("no Chords track");
  const { version: before } = await call("save_version", { name: "before" });
  await call("set_points_automation", {
    trackId: chords.id,
    target: "volume",
    points: [
      { beat: 24, value: chords.volumeDb },
      { beat: 32, value: chords.volumeDb + 6 },
    ],
  });
  const { version: after } =
    mode === "no-after" ? { version: undefined } : await call("save_version", { name: "after" });
  await call("diff_versions", { from: before.id, to: after?.id ?? "current" });
  await call("export_audio", { path: exportPath, format: "mp3", bitrate: mode === "192" ? 192 : 320 });
}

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
if (scenario === "m4-versions") {
  await versionAndExport(process.env.FAKE_CLAUDE_M4 ?? "full");
  answer = "Saved before and after, compared them and exported the MP3.";
} else if (scenario === "m3-listen") {
  await fixLoudestTrack(process.env.FAKE_CLAUDE_M3 ?? "fix");
  answer = "Lowered the loudest track.";
} else if (scenario === "m2-mix") {
  if (process.env.FAKE_CLAUDE_M2 !== "none") await mixChords();
  answer = "Mixed the chords.";
} else {
  await buildLoop();
  answer = "Created Chords and Bass.";
}
await client.close();
events.push({ type: "result", subtype: "success", result: answer });
for (const event of events) process.stdout.write(`${JSON.stringify(event)}\n`);
