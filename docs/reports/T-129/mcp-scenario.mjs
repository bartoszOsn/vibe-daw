// T-129 AC1/AC3 through the MCP tools against the real engine: set, change, move, remove, undo, save, open.
// Needs: engine built (build/linux-debug), `pnpm --filter @vibe-daw/mcp-server build`. Run: node docs/reports/T-129/mcp-scenario.mjs
import assert from "node:assert/strict";
import { spawn } from "node:child_process";
import { mkdtempSync, rmSync } from "node:fs";
import { createRequire } from "node:module";
import { tmpdir } from "node:os";
import { dirname, join, resolve } from "node:path";
import { createInterface } from "node:readline";
import { fileURLToPath, pathToFileURL } from "node:url";

const root = resolve(dirname(fileURLToPath(import.meta.url)), "../../..");
const require = createRequire(join(root, "mcp-server", "package.json"));
const sdk = async (name) => import(pathToFileURL(require.resolve(`@modelcontextprotocol/sdk/${name}`)).href);
const { Client } = await sdk("client/index.js");
const { StdioClientTransport } = await sdk("client/stdio.js");

const home = mkdtempSync(join(tmpdir(), "t129-"));
const env = { ...process.env, HOME: home, XDG_CONFIG_HOME: join(home, ".config"), TMPDIR: home };
delete env.DISPLAY;
const engine = spawn(join(root, "build/linux-debug/bin/vibe-engine"), ["--headless", "--port", "0"], {
  env,
  stdio: ["ignore", "pipe", "inherit"],
});
const client = new Client({ name: "t129-acceptance", version: "0.0.0" });
try {
  const port = await new Promise((done, fail) => {
    engine.on("exit", (code) => fail(new Error(`engine exited ${code}`)));
    createInterface({ input: engine.stdout }).on("line", (line) => {
      const match = /^VIBE_RPC_PORT=(\d+)/.exec(line);
      if (match) done(match[1]);
    });
  });
  await client.connect(
    new StdioClientTransport({
      command: process.execPath,
      args: [join(root, "mcp-server/dist/main.js")],
      env: { ...env, VIBE_ENGINE_URL: `ws://127.0.0.1:${port}` },
      stderr: "inherit",
    }),
  );
  const call = async (name, args = {}) => {
    const result = await client.callTool({ name, arguments: args });
    assert.ok(!result.isError, `${name}: ${result.content[0]?.text}`);
    return JSON.parse(result.content[0].text);
  };
  const keys = async () => (await call("get_project")).keyChanges.map((k) => `${k.start} ${k.name}`);
  const names = (await client.listTools()).tools.map((tool) => tool.name);
  for (const name of ["set_key", "move_key", "remove_key"]) assert.ok(names.includes(name), `no tool ${name}`);

  await call("new_project");
  const track = (await call("create_track", { kind: "midi" })).track.id;
  const clip = (await call("create_midi_clip", { trackId: track, start: 0, length: 8 })).clip.id;
  await call("add_notes", {
    clipId: clip,
    notes: [61, 63, 66, 68, 70, 60].map((pitch, i) => ({ pitch, start: i, length: 0.5, velocity: 50 + i })),
  });
  const notes = async () => JSON.stringify(await call("list_notes", { clipId: clip }));
  const before = await notes();
  assert.deepEqual(await keys(), []);

  const first = (await call("set_key", { root: "D", scale: "minor" })).keyChange;
  assert.deepEqual(first.notes, ["D", "E", "F", "G", "A", "Bb", "C"]);
  const second = (await call("set_key", { root: "A#", scale: "major", start: 16 })).keyChange;
  assert.equal(second.name, "Bb major");
  await call("set_key", { root: "F#", scale: "harmonicMinor", start: 16 });
  await call("move_key", { keyChangeId: second.id, start: 32 });
  await call("remove_key", { keyChangeId: first.id });
  const states = [
    [],
    ["0 D minor"],
    ["0 D minor", "16 Bb major"],
    ["0 D minor", "16 F# harmonic minor"],
    ["0 D minor", "32 F# harmonic minor"],
    ["32 F# harmonic minor"],
  ];
  assert.deepEqual(await keys(), states.at(-1));
  assert.equal(await notes(), before, "notes changed by key edits");
  for (let i = states.length - 2; i >= 0; --i) {
    await call("undo_edit");
    assert.deepEqual(await keys(), states[i]);
    console.log(`undo -> ${JSON.stringify(states[i])}`);
  }
  assert.equal(await notes(), before);
  for (let i = 1; i < states.length; ++i) {
    await call("redo_edit");
    assert.deepEqual(await keys(), states[i]);
  }
  await call("set_key", { root: "E", scale: "blues", start: 2.5 });
  const saved = (await call("get_project")).keyChanges;
  const path = join(home, "Key.vibe");
  await call("save_project", { path });
  await call("new_project");
  assert.deepEqual(await keys(), []);
  await call("open_project", { path });
  const opened = (await call("get_project")).keyChanges;
  assert.deepEqual(opened, saved);
  const project = await call("get_project");
  const openedClip = project.tracks.flatMap((t) => t.clips ?? [])[0];
  assert.equal(JSON.stringify((await call("list_notes", { clipId: openedClip.id })).notes), JSON.stringify(JSON.parse(before).notes));
  console.log("saved and opened:", opened.map((k) => `${k.start} ${k.name}`).join(", "));
  console.log("OK");
} finally {
  await client.close().catch(() => {});
  engine.kill("SIGTERM");
  await new Promise((done) => (engine.exitCode === null ? engine.once("exit", done) : done()));
  rmSync(home, { recursive: true, force: true });
}
