// T-075 recording UI: input selector, arm and record buttons in the UI against an engine with the test
// devices (`--test-devices`, ADR-097: audio device "Vibe Test" with inputs "1/2", virtual MIDI
// input "Vibe Test MIDI In"). Arm + record + stop creates a clip on the armed track (AC1), the growing
// clip is drawn while recording (screenshot for the report, AC3), refusals show in the status bar; the
// metronome toggle and the count-in selector change transport.get (AC2, on the shared engine).
// The recording tests use their own engine with its own temporary HOME (the shared engine of the other
// tests runs without test devices).
import type { ChildProcess } from "node:child_process";
import { mkdirSync, mkdtempSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import type { Page } from "@playwright/test";
import type { MidiInput, Track } from "@vibe-daw/schema";
import { EngineClient } from "../src/engine/rpcClient";
import { expect, openUi, test, uiUrl } from "./fixtures";
import { engineBinary, startEngine, stopEngine } from "./global-setup";

const repoRoot = resolve(dirname(fileURLToPath(import.meta.url)), "../..");
const reportDir = resolve(repoRoot, "docs/reports/T-075");

function isolatedEnv(home: string): NodeJS.ProcessEnv {
  const dirs = {
    HOME: home,
    USERPROFILE: home,
    XDG_CONFIG_HOME: join(home, ".config"),
    APPDATA: join(home, "AppData", "Roaming"),
    LOCALAPPDATA: join(home, "AppData", "Local"),
    TMPDIR: home,
    TMP: home,
    TEMP: home,
  };
  for (const dir of Object.values(dirs)) mkdirSync(dir, { recursive: true });
  const env: NodeJS.ProcessEnv = { ...process.env, ...dirs };
  delete env["DISPLAY"];
  return env;
}

const sleep = (ms: number): Promise<void> => new Promise((done) => setTimeout(done, ms));

/**
 * Waits until Tracktion's device lists stopped changing after start-up / a device change (a rebuild would
 * end a recording in progress, ADR-105) and returns the virtual test MIDI input.
 */
async function settledTestMidiInput(agent: EngineClient): Promise<MidiInput> {
  const deadline = Date.now() + 15_000;
  let previous = "";
  let sameReads = 0;
  for (;;) {
    const { inputs } = await agent.call("midi.listInputs", {});
    const snapshot = JSON.stringify([inputs, await agent.call("audio.getDevices", {})]);
    const input = inputs.find((candidate) => candidate.name === "Vibe Test MIDI In");
    sameReads = input !== undefined && snapshot === previous ? sameReads + 1 : 0;
    previous = snapshot;
    if (input !== undefined && sameReads >= 2) return input;
    if (Date.now() > deadline) throw new Error(`the device lists did not settle: ${snapshot}`);
    await sleep(100);
  }
}

/** Plays MIDI on the virtual test input (test.injectMidi is a test-only RPC command, not in the schema). */
async function injectMidi(
  agent: EngineClient,
  events: readonly { sampleTime: number; bytes: readonly number[] }[],
): Promise<void> {
  // The typed client only knows schema commands; this test command has the same JSON-RPC shape.
  const untyped = agent as unknown as { call(method: string, params: unknown): Promise<unknown> };
  await untyped.call("test.injectMidi", { events, relative: true });
}

async function trackOf(agent: EngineClient, trackId: string): Promise<Track> {
  const project = await agent.call("project.get", {});
  const track = project.tracks.find((candidate) => candidate.id === trackId);
  if (track === undefined) throw new Error(`track ${trackId} not found`);
  return track;
}

/** Chooses the input and arms the track through its header. */
async function armThroughHeader(
  page: Page,
  agent: EngineClient,
  track: Track,
  inputLabel: string,
): Promise<void> {
  await page.getByLabel(`Input of ${track.name}`).selectOption({ label: inputLabel });
  await expect.poll(async () => (await trackOf(agent, track.id)).input !== undefined).toBe(true);
  const arm = page.getByRole("button", { name: `Arm ${track.name}` });
  await expect(arm).toBeEnabled();
  await arm.click();
  await expect(arm).toHaveAttribute("aria-pressed", "true");
  expect((await trackOf(agent, track.id)).armed).toBe(true);
}

/** The recorded length (beats) of the growing clip in the lane of `trackId`. */
async function recordingLength(page: Page, trackId: string): Promise<number> {
  const clip = page.getByTestId(`lane-${trackId}`).getByTestId("recording-clip");
  if ((await clip.count()) === 0) return 0;
  return Number(await clip.getAttribute("data-length"));
}

test.describe("with the test devices", () => {
  let home = "";
  let engine: ChildProcess | undefined;
  let engineUrl = "";
  let agent: EngineClient | undefined;
  let midiInput: MidiInput | undefined;

  test.beforeAll(async () => {
    test.setTimeout(90_000);
    home = mkdtempSync(join(tmpdir(), "vibe-ui-recording-"));
    const started = await startEngine(engineBinary(), isolatedEnv(home), ["--test-devices"]);
    started.engine.removeAllListeners("exit");
    engine = started.engine;
    engineUrl = `ws://127.0.0.1:${String(started.port)}`;
    const client = new EngineClient(engineUrl, { reconnect: false });
    await client.connect();
    agent = client;
  });

  test.afterAll(async () => {
    agent?.close();
    if (engine !== undefined) await stopEngine(engine);
    rmSync(home, { recursive: true, force: true });
  });

  /** A new project on the test-device engine and the UI opened on it. */
  async function setUp(page: Page): Promise<EngineClient> {
    if (agent === undefined) throw new Error("engine not started");
    await agent.call("project.new", {});
    await agent.call("audio.setDevice", { type: "Vibe Test" });
    midiInput = await settledTestMidiInput(agent);
    await page.goto(`${uiUrl()}/?engine=${encodeURIComponent(engineUrl)}`);
    await expect(page.getByRole("status", { name: "Engine connection" })).toHaveText("Connected");
    await expect(page.getByRole("button", { name: "Add MIDI track" })).toBeEnabled();
    return agent;
  }

  test("T-075 AC1 arm + record + stop through the UI creates an audio clip on the armed track", async ({
    page,
  }) => {
    test.setTimeout(60_000);
    const agent = await setUp(page);
    const { track } = await agent.call("track.create", { kind: "audio", name: "Vocal" });
    const { track: other } = await agent.call("track.create", { kind: "audio", name: "Unarmed" });
    await armThroughHeader(page, agent, track, "1/2");
    expect((await trackOf(agent, track.id)).input?.audioChannels).toEqual(["Test In 1", "Test In 2"]);

    const record = page.getByRole("button", { name: "Record", exact: true });
    await record.click();
    await expect(record).toHaveAttribute("aria-pressed", "true");
    // The growing clip: drawn on the armed track only, longer with every progress notification.
    await expect.poll(() => recordingLength(page, track.id), { timeout: 10_000 }).toBeGreaterThan(0.5);
    const first = await recordingLength(page, track.id);
    await expect
      .poll(() => recordingLength(page, track.id), { timeout: 10_000 })
      .toBeGreaterThan(first + 0.5);
    await expect(page.getByTestId(`lane-${other.id}`).getByTestId("recording-clip")).toHaveCount(0);
    await expect(page.getByTestId(`lane-${track.id}`).getByTestId("recording-clip")).toHaveAttribute(
      "data-recording-kind",
      "audio",
    );

    await page.getByRole("button", { name: "Stop", exact: true }).click();
    await expect(record).toHaveAttribute("aria-pressed", "false");
    // The growing clip is replaced by the real clip.
    const lane = page.getByTestId(`lane-${track.id}`);
    await expect(lane.getByTestId("recording-clip")).toHaveCount(0);
    await expect(lane.locator("[data-clip-kind='audio']")).toHaveCount(1);
    const clips = (await trackOf(agent, track.id)).clips;
    expect(clips).toHaveLength(1);
    expect(clips[0]).toMatchObject({ kind: "audio", start: 0 });
    expect(clips[0]?.audioFile).toMatch(/^audio\/[0-9a-f]{64}\.wav$/);
    expect(clips[0]?.length ?? 0).toBeGreaterThan(1);
    expect((await trackOf(agent, other.id)).clips).toEqual([]);
  });

  test("T-075 AC1 F9 records an armed MIDI track and shows the notes while they are played", async ({
    page,
  }) => {
    test.setTimeout(60_000);
    const agent = await setUp(page);
    const { track } = await agent.call("track.create", { kind: "midi", name: "Keys" });
    await armThroughHeader(page, agent, track, "Vibe Test MIDI In");
    expect((await trackOf(agent, track.id)).input?.midiInput).toBe(midiInput?.id);

    await page.locator("body").click({ position: { x: 5, y: 5 } }); // focus outside any field
    await page.keyboard.press("F9");
    const record = page.getByRole("button", { name: "Record", exact: true });
    await expect(record).toHaveAttribute("aria-pressed", "true");
    await expect.poll(() => recordingLength(page, track.id), { timeout: 10_000 }).toBeGreaterThan(0.25);
    await injectMidi(agent, [
      { sampleTime: 0, bytes: [0x90, 60, 100] },
      { sampleTime: 9600, bytes: [0x80, 60, 0] },
      { sampleTime: 9600, bytes: [0x90, 64, 90] },
      { sampleTime: 19200, bytes: [0x80, 64, 0] },
    ]);
    const growing = page.getByTestId(`lane-${track.id}`).getByTestId("recording-clip");
    await expect(growing).toHaveAttribute("data-recording-kind", "midi");
    await expect(growing.getByTestId("clip-notes")).toHaveAttribute("data-note-count", "2", {
      timeout: 10_000,
    });

    await page.keyboard.press("F9"); // while recording: finishes the take
    await expect(record).toHaveAttribute("aria-pressed", "false");
    const lane = page.getByTestId(`lane-${track.id}`);
    await expect(lane.getByTestId("recording-clip")).toHaveCount(0);
    await expect(lane.locator("[data-clip-kind='midi']")).toHaveCount(1);
    await expect(lane.locator("[data-clip-kind='midi']").getByTestId("clip-notes")).toHaveAttribute(
      "data-note-count",
      "2",
    );
    const clips = (await trackOf(agent, track.id)).clips;
    expect(clips).toHaveLength(1);
    expect(clips[0]).toMatchObject({ kind: "midi", start: 0, noteCount: 2 });
  });

  test("T-075 a recording started by an agent over RPC shows the growing clip in the UI", async ({
    page,
  }) => {
    test.setTimeout(60_000);
    const agent = await setUp(page);
    const { track } = await agent.call("track.create", { kind: "audio", name: "Agent take" });
    await agent.call("track.setInput", { trackId: track.id, audioChannels: ["Test In 1", "Test In 2"] });
    await agent.call("track.setArmed", { trackId: track.id, armed: true });
    await expect(page.getByRole("button", { name: `Arm ${track.name}` })).toHaveAttribute(
      "aria-pressed",
      "true",
    );

    await agent.call("transport.record", {});
    const record = page.getByRole("button", { name: "Record", exact: true });
    await expect(record).toHaveAttribute("aria-pressed", "true");
    await expect.poll(() => recordingLength(page, track.id), { timeout: 10_000 }).toBeGreaterThan(0.5);
    const first = await recordingLength(page, track.id);
    await expect
      .poll(() => recordingLength(page, track.id), { timeout: 10_000 })
      .toBeGreaterThan(first + 0.5);

    await agent.call("transport.stop", {});
    await expect(record).toHaveAttribute("aria-pressed", "false");
    const lane = page.getByTestId(`lane-${track.id}`);
    await expect(lane.getByTestId("recording-clip")).toHaveCount(0);
    await expect(lane.locator("[data-clip-kind='audio']")).toHaveCount(1);
  });

  test("T-075 refusals: nothing armed and loop on are shown to the user", async ({ page }) => {
    const agent = await setUp(page);
    const { track } = await agent.call("track.create", { kind: "audio", name: "Guitar" });
    const record = page.getByRole("button", { name: "Record", exact: true });
    await record.click();
    await expect(page.getByRole("alert")).toContainText("Nothing to record: arm a track");
    await expect(record).toHaveAttribute("aria-pressed", "false");

    await armThroughHeader(page, agent, track, "1");
    await page.getByRole("button", { name: "Loop", exact: true }).click();
    await expect.poll(async () => (await agent.call("transport.get", {})).loop.enabled).toBe(true);
    await record.click();
    await expect(page.getByRole("alert")).toContainText("Loop recording is not supported");
    expect((await agent.call("transport.get", {})).recording.active).toBe(false);
    expect((await trackOf(agent, track.id)).clips).toEqual([]);
  });

  test("T-075 monitor selector sets track.setMonitor and disarm works", async ({ page }) => {
    const agent = await setUp(page);
    const { track } = await agent.call("track.create", { kind: "audio", name: "Bass" });
    await page.getByLabel(`Monitor of ${track.name}`).selectOption("off");
    await expect.poll(async () => (await trackOf(agent, track.id)).monitor).toBe("off");
    await page.getByLabel(`Monitor of ${track.name}`).selectOption("in");
    await expect.poll(async () => (await trackOf(agent, track.id)).monitor).toBe("in");
    await expect(page.getByRole("button", { name: `Arm ${track.name}` })).toBeDisabled(); // no input yet
    await armThroughHeader(page, agent, track, "2");
    await page.getByRole("button", { name: `Arm ${track.name}` }).click();
    await expect.poll(async () => (await trackOf(agent, track.id)).armed).toBe(false);
    await page.getByLabel(`Input of ${track.name}`).selectOption({ label: "No input" });
    await expect.poll(async () => (await trackOf(agent, track.id)).input).toBeUndefined();
  });

  test("T-075 AC3 screenshot while recording an audio and a MIDI track", async ({ page }) => {
    test.setTimeout(60_000);
    const agent = await setUp(page);
    const { track: audio } = await agent.call("track.create", { kind: "audio", name: "Vocal" });
    const { track: midi } = await agent.call("track.create", { kind: "midi", name: "Keys" });
    // An earlier clip on another track, so the picture shows finished clips next to the growing ones.
    const { track: drums } = await agent.call("track.create", { kind: "midi", name: "Drums" });
    const { clip } = await agent.call("clip.createMidi", { trackId: drums.id, start: 0, length: 8 });
    await agent.call("notes.add", {
      clipId: clip.id,
      notes: [0, 1, 2, 3, 4, 5, 6, 7].map((beat) => ({
        pitch: 36 + (beat % 2) * 2,
        start: beat,
        length: 0.5,
      })),
    });
    await armThroughHeader(page, agent, audio, "1/2");
    await armThroughHeader(page, agent, midi, "Vibe Test MIDI In");
    await page.getByRole("button", { name: "Metronome" }).click();

    await page.getByRole("button", { name: "Record", exact: true }).click();
    await expect.poll(() => recordingLength(page, midi.id), { timeout: 10_000 }).toBeGreaterThan(0.25);
    // A short melody: quarter notes at 120 BPM (one beat = 24000 samples at 48 kHz); the last one is held.
    const pitches = [60, 64, 67, 72, 67];
    const events = pitches.flatMap((pitch, index) => {
      const on = { sampleTime: index * 24000, bytes: [0x90, pitch, 80 + index * 8] };
      const off = { sampleTime: index * 24000 + 18000, bytes: [0x80, pitch, 0] };
      return index === pitches.length - 1 ? [on] : [on, off];
    });
    await injectMidi(agent, events);
    const growing = page.getByTestId(`lane-${midi.id}`).getByTestId("recording-clip");
    await expect(growing.getByTestId("clip-notes")).toHaveAttribute("data-note-count", "5", {
      timeout: 15_000,
    });
    await expect.poll(() => recordingLength(page, audio.id), { timeout: 10_000 }).toBeGreaterThan(5);

    mkdirSync(reportDir, { recursive: true });
    await page.screenshot({ path: resolve(reportDir, "recording.png") });

    await page.getByRole("button", { name: "Stop", exact: true }).click();
    await expect(page.getByTestId("recording-clip")).toHaveCount(0);
    expect((await trackOf(agent, audio.id)).clips).toHaveLength(1);
    expect((await trackOf(agent, midi.id)).clips).toHaveLength(1);
  });
});

test("T-075 AC2 metronome toggle and count-in selector change transport.get", async ({ page, agent }) => {
  await openUi(page);
  const metronome = page.getByRole("button", { name: "Metronome" });
  await expect(metronome).toHaveAttribute("aria-pressed", "false");
  // ADR-100: the tooltip warns that the click is not metered and never rendered.
  await expect(metronome).toHaveAttribute("title", /above 0 dBFS.*no clipping/);
  await expect(metronome).toHaveAttribute("title", /never in renders/);
  expect((await agent.call("transport.get", {})).metronome.enabled).toBe(false);

  await metronome.click();
  await expect.poll(async () => (await agent.call("transport.get", {})).metronome.enabled).toBe(true);
  await expect(metronome).toHaveAttribute("aria-pressed", "true");

  await page.getByLabel("Count-in").selectOption({ label: "Count-in 2 bars" });
  await expect.poll(async () => (await agent.call("transport.get", {})).metronome.countInBars).toBe(2);
  expect((await agent.call("transport.get", {})).metronome.enabled).toBe(true);

  await metronome.click();
  await expect.poll(async () => (await agent.call("transport.get", {})).metronome.enabled).toBe(false);
  await expect(metronome).toHaveAttribute("aria-pressed", "false");

  // An agent's change shows in the bar too.
  await agent.call("transport.setMetronome", { enabled: true, countInBars: 1 });
  await expect(metronome).toHaveAttribute("aria-pressed", "true");
  await expect(page.getByLabel("Count-in")).toHaveValue("1");
});
