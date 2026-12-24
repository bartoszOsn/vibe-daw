// T-119 AC3 acceptance: every listed command on a looped clip (MIDI and audio), over RPC against a headless engine.
// After each command: undo/redo restore the project exactly, a tempo change keeps the loop in beats and undoes
// exactly, and save/open gives the same project (before and after a tempo change).
// Run from the repository root after the build: node docs/reports/T-119/loop-matrix.mjs [path/to/vibe-engine]
import assert from "node:assert/strict";
import { spawn } from "node:child_process";
import { mkdtempSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { join, resolve } from "node:path";
import { createInterface } from "node:readline";

const binary = resolve(process.argv[2] ?? "build/linux-debug/bin/vibe-engine");
const home = mkdtempSync(join(tmpdir(), "vibe-t119-"));
const env = { ...process.env, HOME: home, XDG_CONFIG_HOME: join(home, ".config"), TMPDIR: home };
delete env.DISPLAY;
const engine = spawn(binary, ["--headless", "--port", "0"], { env, stdio: ["ignore", "pipe", "ignore"] });
const exited = new Promise((done) => engine.once("exit", done));

let socket;
let nextId = 1;
const pending = new Map();
const call = (method, params = {}) =>
  new Promise((done, fail) => {
    const id = nextId++;
    pending.set(id, { done, fail: (e) => fail(new Error(`${method} ${JSON.stringify(params)}: ${e}`)) });
    socket.send(JSON.stringify({ jsonrpc: "2.0", id, method, params }));
  });

function wav(path, seconds, rate = 48000) {
  const frames = Math.round(seconds * rate);
  const data = Buffer.alloc(44 + frames * 2);
  data.write("RIFF", 0);
  data.writeUInt32LE(36 + frames * 2, 4);
  data.write("WAVEfmt ", 8);
  data.writeUInt32LE(16, 16);
  data.writeUInt16LE(1, 20);
  data.writeUInt16LE(1, 22);
  data.writeUInt32LE(rate, 24);
  data.writeUInt32LE(rate * 2, 28);
  data.writeUInt16LE(2, 32);
  data.writeUInt16LE(16, 34);
  data.write("data", 36);
  data.writeUInt32LE(frames * 2, 40);
  for (let i = 0; i < frames; i++) data.writeInt16LE(Math.round(8000 * Math.sin(i / 17)), 44 + i * 2);
  writeFileSync(path, data);
}

async function snapshot() {
  const project = await call("project.get");
  const state = { tempoBpm: project.tempoBpm, tracks: project.tracks, notes: {} };
  for (const track of project.tracks)
    for (const clip of track.clips)
      if (clip.kind === "midi") state.notes[clip.id] = (await call("notes.list", { clipId: clip.id })).notes;
  return state;
}

const clipsOf = (state) => state.tracks.flatMap((t) => t.clips);

function assertSameBeats(before, after, label) {
  const a = clipsOf(before);
  const b = clipsOf(after);
  assert.equal(b.length, a.length, label);
  a.forEach((clip, i) => {
    assert.equal(b[i].start, clip.start, `${label}: start`);
    // An unlooped (unwarped) audio clip keeps its length in seconds instead, as before T-119.
    const lengthFactor = clip.kind === "audio" && !clip.loop ? after.tempoBpm / before.tempoBpm : 1;
    assert.ok(Math.abs(b[i].length - clip.length * lengthFactor) < 1e-6, `${label}: length`);
    assert.equal(b[i].loop?.length, clip.loop?.length, `${label}: loop.length`);
    assert.equal(b[i].loop?.offset, clip.loop?.offset, `${label}: loop.offset`);
    if (clip.loop) {
      // MIDI: same content beats. Audio: same place in the file (seconds), so beats scale with the tempo.
      const factor = clip.kind === "audio" ? after.tempoBpm / before.tempoBpm : 1;
      assert.ok(Math.abs(b[i].loop.start - clip.loop.start * factor) < 1e-6, `${label}: loop.start`);
    }
  });
  assert.deepEqual(after.notes, before.notes, `${label}: notes`);
}

async function tempoRoundTrip(label) {
  const before = await snapshot();
  await call("transport.setTempo", { tempoBpm: 91 });
  const changed = await snapshot();
  assertSameBeats(before, changed, `${label}, tempo change`);
  await call("edit.undo");
  assert.deepEqual(await snapshot(), before, `${label}: undo of the tempo change`);
  await call("edit.redo");
  assert.deepEqual(await snapshot(), changed, `${label}: redo of the tempo change`);
  await call("edit.undo");
}

async function saveOpen(folder) {
  const before = await snapshot();
  await call("project.save", { path: folder });
  await call("project.new");
  await call("project.open", { path: folder });
  assert.deepEqual(await snapshot(), before, "save/open");
}

let checks = 0;
async function scenario(kind) {
  const steps = [
    ["clip.setLoop", { enabled: true, loopLength: 4 }],
    ["clip.resize", { length: 18 }],
    ["clip.setStart", { start: 9.3 }],
    ["clip.setStart", { start: 5 }],
    ["clip.move", { start: 40.5 }],
    ["clip.duplicate", {}],
    ["clip.setLoop", { enabled: true, loopStart: 1, loopLength: 2.5 }],
    ["clip.setLoop", { enabled: false }],
  ];
  await call("project.new");
  await call("transport.setTempo", { tempoBpm: 133 });
  const { track } = await call("track.create", { kind });
  let clipId;
  if (kind === "midi") {
    clipId = (await call("clip.createMidi", { trackId: track.id, start: 8, length: 4 })).clip.id;
    await call("notes.add", {
      clipId,
      notes: [
        { pitch: 60, start: 0, length: 1, velocity: 100 },
        { pitch: 64, start: 3, length: 2, velocity: 90 },
      ],
    });
  } else {
    const file = join(home, "source.wav");
    wav(file, (4 * 60) / 133 + 0.05);
    clipId = (await call("clip.importAudio", { trackId: track.id, filePath: file, start: 8 })).clip.id;
  }

  // Run the steps one after another; each is checked on the state the previous ones left behind (reopened from disk).
  for (const [n, [method, params]] of steps.entries()) {
    const label = `${kind} #${n} ${method} ${JSON.stringify(params)}`;
    const before = await snapshot();
    await call(method, { clipId, ...params });
    const after = await snapshot();
    assert.notDeepEqual(after, before, `${label}: changed nothing`);
    await call("edit.undo");
    assert.deepEqual(await snapshot(), before, `${label}: undo`);
    await call("edit.redo");
    assert.deepEqual(await snapshot(), after, `${label}: redo`);
    await tempoRoundTrip(label);
    await saveOpen(join(home, `${kind}-${n}.vibe`));
    // Saved with another tempo, then opened.
    await call("transport.setTempo", { tempoBpm: 171.5 });
    await saveOpen(join(home, `${kind}-${n}-tempo.vibe`));
    await call("transport.setTempo", { tempoBpm: 133 });
    assertSameBeats(after, await snapshot(), `${label}, tempo there and back`);
    checks++;
    console.log(`ok   ${label}`);
  }
}

try {
  const port = await new Promise((done, fail) => {
    setTimeout(() => fail(new Error("engine did not start")), 60_000).unref();
    createInterface({ input: engine.stdout }).on("line", (line) => {
      const match = /^VIBE_RPC_PORT=(\d+)/.exec(line);
      if (match) done(match[1]);
    });
  });
  socket = new WebSocket(`ws://127.0.0.1:${port}`);
  socket.addEventListener("message", ({ data }) => {
    const message = JSON.parse(data);
    const request = pending.get(message.id);
    if (!request) return;
    pending.delete(message.id);
    if (message.error) request.fail(JSON.stringify(message.error));
    else request.done(message.result);
  });
  await new Promise((done, fail) => {
    socket.addEventListener("open", done);
    socket.addEventListener("error", fail);
  });
  await scenario("midi");
  await scenario("audio");
  console.log(`PASS: ${checks} command checks`);
} finally {
  socket?.close();
  engine.kill("SIGTERM");
  await exited;
  rmSync(home, { recursive: true, force: true });
}
