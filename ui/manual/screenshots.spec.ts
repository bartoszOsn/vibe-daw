// Screenshots of the user manual. Each test takes the pictures of one page or topic, so one picture can be renewed
// alone: `pnpm --filter ui manual:screenshots -g mixer`. The pictures show the real UI on a real engine with the
// test devices; only the desktop bridge and the platform in "Connect AI" are set to what a Windows user sees.
import type { ChildProcess } from "node:child_process";
import { mkdirSync, mkdtempSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { expect, type Locator, type Page, test } from "@playwright/test";
import { uiUrl } from "../e2e/fixtures";
import { engineBinary, isolatedEnv, startEngine, stopEngine } from "../e2e/global-setup";
import { EngineClient } from "../src/engine/rpcClient";
import { buildDemoSong, type DemoSong } from "./demoSong";

const images = resolve(dirname(fileURLToPath(import.meta.url)), "../../docs/manual/images");
const PORT = "7653";
const engineUrl = `ws://127.0.0.1:${PORT}`;
const sleep = (ms: number): Promise<void> => new Promise((done) => setTimeout(done, ms));

let home = "";
let engine: ChildProcess;
let agent: EngineClient;
let song: DemoSong;
let songs = 0;

async function start(): Promise<void> {
  ({ engine } = await startEngine(engineBinary(), isolatedEnv(home, { fakeMcpServer: false }), [
    "--test-devices",
    "--port",
    PORT,
  ]));
  agent = new EngineClient(engineUrl, { reconnect: false });
  await agent.connect();
}

test.beforeAll(async () => {
  mkdirSync(images, { recursive: true });
  home = mkdtempSync(join(tmpdir(), "vibe-manual-"));
  await start();
  await agent.call("audio.setDevice", { type: "Vibe Test" });
});
test.afterAll(async () => {
  agent.close();
  await stopEngine(engine);
  rmSync(home, { recursive: true, force: true });
});

/** A new project; with `demo` the demo song, saved as "Night Drive". */
async function newProject(demo = true): Promise<void> {
  await agent.call("transport.stop", {});
  await agent.call("project.new", {});
  if (!demo) return;
  songs += 1;
  const folder = join(home, `songs-${String(songs)}`);
  mkdirSync(folder, { recursive: true });
  song = await buildDemoSong(agent, folder);
  await agent.call("project.save", { path: join(folder, "Night Drive.vibe") });
}

interface View {
  detailHeight?: number;
  detailCollapsed?: boolean;
  bottomView?: "detail" | "mixer" | "versions";
  browserCollapsed?: boolean;
}

/** Opens the UI as the desktop app shows it: with the Help menu and "Browse…" buttons. */
async function open(page: Page, view: View = {}): Promise<void> {
  await page.addInitScript((layout) => {
    localStorage.setItem("vibe-daw.layout.v1", JSON.stringify(layout));
    const none = () => Promise.resolve(null);
    window.vibeNative = {
      version: 1,
      appInfo: { version: "0.1.0", channel: "production" },
      ping: (nonce = "") => Promise.resolve({ pong: nonce, app: "Vibe DAW", version: "0.1.0" }),
      chooseAudioFile: none,
      chooseProjectToOpen: none,
      chooseProjectSaveLocation: none,
      chooseExportLocation: none,
      onFilesDropped: () => () => undefined,
    };
  }, view);
  await page.goto(`${uiUrl()}/?engine=${encodeURIComponent(engineUrl)}`);
  await expect(page.getByRole("status", { name: "Engine connection" })).toHaveText("Connected");
  await expect(page.getByRole("button", { name: "Add MIDI track" })).toBeEnabled();
  await sleep(400); // waveforms and note previews
}

/**
 * Saves the page, or the part of it around `parts`, cut off at the left edge of `until`.
 * The mouse is parked, so no hover effect is in the picture.
 */
async function shot(
  page: Page,
  name: string,
  parts: Locator[] = [],
  { margin = 0, until }: { margin?: number; until?: Locator } = {},
): Promise<void> {
  await page.mouse.move(1, 819);
  await sleep(150);
  const path = join(images, `${name}.png`);
  if (parts.length === 0) {
    await page.screenshot({ path });
    return;
  }
  const boxes = await Promise.all(parts.map((part) => part.boundingBox()));
  const found = boxes.filter((box) => box !== null);
  expect(found, `${name}: every part is visible`).toHaveLength(parts.length);
  const size = page.viewportSize() ?? { width: 0, height: 0 };
  const left = Math.max(0, Math.min(...found.map((box) => box.x)) - margin);
  const top = Math.max(0, Math.min(...found.map((box) => box.y)) - margin);
  const limit = (await until?.boundingBox())?.x ?? size.width;
  const right = Math.min(limit, Math.max(...found.map((box) => box.x + box.width)) + margin);
  const bottom = Math.min(size.height, Math.max(...found.map((box) => box.y + box.height)) + margin);
  await page.screenshot({ path, clip: { x: left, y: top, width: right - left, height: bottom - top } });
}

const header = (page: Page, trackId: string): Locator => page.getByTestId(`track-header-${trackId}`);
const lane = (page: Page, trackId: string): Locator => page.getByTestId(`lane-${trackId}`);
const showDevices = (page: Page, trackId: string): Promise<void> =>
  header(page, trackId).locator(".track-name").click();
/** Plays from `beat` long enough for meters and spectra to show something. */
async function play(beat: number, ms = 1500): Promise<void> {
  await agent.call("transport.setPosition", { position: beat });
  await agent.call("transport.play", {});
  await sleep(ms);
}

async function addEffect(trackId: string, pluginId: string, values: Record<string, number | string>) {
  const { device } = await agent.call("device.addEffect", { trackId, pluginId });
  for (const [parameterId, value] of Object.entries(values))
    await agent.call("device.setParameter", {
      deviceId: device.id,
      parameterId,
      ...(typeof value === "number" ? { value } : { text: value }),
    });
  return device.id;
}

test("empty project", async ({ page }) => {
  await newProject(false);
  await open(page);
  await shot(page, "empty-project");
});

test("overview", async ({ page }) => {
  await newProject();
  await open(page, { detailHeight: 300 });
  await lane(page, song.lead).locator("[data-clip-id]").first().dblclick();
  await play(18);
  await shot(page, "overview");
  await agent.call("transport.stop", {});
  await shot(page, "transport-bar", [page.getByTestId("transport-bar")]);
});

test("menus", async ({ page }) => {
  await newProject();
  await open(page);
  await page.getByRole("button", { name: "File", exact: true }).click();
  await shot(
    page,
    "menu-file",
    [page.getByRole("menu"), page.getByRole("button", { name: "File", exact: true })],
    {
      margin: 12,
    },
  );
  await page.keyboard.press("Escape");
  await header(page, song.vocal).click({ button: "right", position: { x: 60, y: 10 } });
  await shot(page, "track-menu", [page.getByRole("menu"), header(page, song.vocal)], { margin: 12 });
});

test("arrangement", async ({ page }) => {
  await newProject();
  await open(page, { detailCollapsed: true });
  await shot(page, "arrangement", [page.getByTestId("arrangement-view")]);
  await shot(page, "track-headers", [header(page, song.drums), header(page, song.vocal)], { margin: 2 });
  await shot(
    page,
    "looped-clip",
    [
      lane(page, song.drums).locator("[data-clip-id]"),
      lane(page, song.bass).locator("[data-clip-id]").first(),
    ],
    { margin: 4, until: header(page, song.drums) },
  );
});

test("audio clip", async ({ page }) => {
  await newProject();
  await open(page, { detailCollapsed: true });
  await lane(page, song.vocal).locator("[data-clip-id]").click();
  await shot(page, "audio-clip", [lane(page, song.vocal).locator("[data-clip-id]")], {
    margin: 8,
    until: header(page, song.vocal),
  });
});

test("piano roll", async ({ page }) => {
  await newProject();
  await open(page, { detailHeight: 440, browserCollapsed: true });
  await lane(page, song.lead).locator("[data-clip-id]").first().dblclick();
  await expect(page.getByTestId("pianoroll-grid")).toBeVisible();
  await sleep(300);
  await shot(page, "piano-roll", [page.getByTestId("detail-panel")]);
  await lane(page, song.drums).locator("[data-clip-id]").dblclick();
  await sleep(500);
  await shot(page, "piano-roll-loop", [page.getByTestId("detail-panel")]);
});

test("browser", async ({ page }) => {
  await newProject();
  await open(page);
  await shot(page, "browser", [page.getByTestId("browser-panel")]);
});

test("instruments", async ({ page }) => {
  await newProject();
  await open(page, { detailHeight: 400, browserCollapsed: true });
  await showDevices(page, song.bass);
  await sleep(500);
  await shot(page, "synth", [page.getByTestId("detail-panel")]);
  await showDevices(page, song.drums);
  await sleep(500);
  await shot(page, "drum-synth", [page.getByTestId("detail-panel")]);
});

test("device chain", async ({ page }) => {
  await newProject();
  const eq = await addEffect(song.vocal, "eq", {
    lowShelfFreq: 120,
    lowShelfGain: -9,
    mid1Freq: 420,
    mid1Gain: -3.5,
    mid2Freq: 3200,
    mid2Gain: 4,
    highShelfFreq: 9000,
    highShelfGain: 3,
  });
  const compressor = await addEffect(song.vocal, "compressor", {
    threshold: -26,
    ratio: 4,
    attack: 5,
    release: 120,
  });
  await agent.call("transport.setLoop", { enabled: false }); // the vocal is behind the loop
  await open(page, { detailHeight: 340, browserCollapsed: true });
  await showDevices(page, song.vocal);
  await play(33, 4000);
  await shot(page, "device-chain", [page.getByTestId("detail-panel")]);
  await shot(page, "eq", [page.getByTestId(`device-${eq}`)]);
  await page.getByTestId(`device-${compressor}`).evaluate((node) => {
    node.scrollIntoView({ inline: "end" });
  });
  await shot(page, "compressor", [page.getByTestId(`device-${compressor}`)]);
  await agent.call("transport.stop", {});
});

test("other effects", async ({ page }) => {
  await newProject();
  const devices = {
    filter: await addEffect(song.chords, "filter", { cutoff: 1800, resonance: 3 }),
    chorus: await addEffect(song.chords, "chorus", { rate: 0.6, depth: 4, mix: 40 }),
    delay: await addEffect(song.delay, "delay", {
      sync: "On",
      noteValue: "1/8 dotted",
      feedback: 45,
      mix: 100,
    }),
    reverb: await addEffect(song.reverb, "reverb", { size: 70, damping: 40, mix: 100 }),
  };
  await open(page, { detailHeight: 340, browserCollapsed: true });
  // The instrument is folded, so the effects behind it fit into the window.
  await showDevices(page, song.chords);
  await page.getByRole("button", { name: /^Show Synth panel$/ }).click();
  await play(17, 2000);
  await shot(page, "filter", [page.getByTestId(`device-${devices.filter}`)]);
  await shot(page, "chorus", [page.getByTestId(`device-${devices.chorus}`)]);
  await agent.call("transport.stop", {});
  await page
    .getByTestId(`device-${devices.filter}`)
    .getByRole("button", { name: /choose a note/ })
    .first()
    .click();
  await shot(
    page,
    "frequency-picker",
    [page.getByTestId(`device-${devices.filter}`), page.getByRole("dialog", { name: /note/i })],
    { margin: 12 },
  );
  await page.keyboard.press("Escape");
  await showDevices(page, song.delay);
  await shot(page, "delay", [page.getByTestId(`device-${devices.delay}`)]);
  await showDevices(page, song.reverb);
  await shot(page, "reverb", [page.getByTestId(`device-${devices.reverb}`)]);
});

test("mixer", async ({ page }) => {
  await newProject();
  await open(page, { detailHeight: 360, bottomView: "mixer", browserCollapsed: true });
  await agent.call("transport.setLoop", { enabled: false }); // so that the vocal plays too
  await play(49, 1500);
  await shot(page, "mixer", [page.getByTestId("detail-panel")]);
  await agent.call("transport.stop", {});
});

test("automation", async ({ page }) => {
  await newProject();
  await agent.call("automation.setPoints", {
    trackId: song.chords,
    target: "volume",
    points: [
      { beat: 0, value: -40 },
      { beat: 16, value: -15 },
      { beat: 30, value: -15 },
      { beat: 32, value: -22 },
      { beat: 48, value: -12 },
      { beat: 60, value: -12 },
      { beat: 64, value: -60 },
    ],
  });
  await open(page, { detailCollapsed: true });
  await page.getByRole("button", { name: "Automation", exact: true }).click();
  await page.getByTestId(`automation-lane-${song.chords}`).scrollIntoViewIfNeeded();
  await sleep(300);
  await shot(page, "automation", [page.getByTestId("arrangement-view")]);
});

test("recording", async ({ page }) => {
  await newProject();
  await agent.call("transport.setLoop", { enabled: false });
  const { track } = await agent.call("track.create", { kind: "audio", name: "Guitar", index: 5 });
  await agent.call("track.setColor", { trackId: track.id, color: "#6FBF73" });
  await agent.call("track.setInput", { trackId: track.id, audioChannels: ["Test In 1"] });
  await agent.call("track.setArmed", { trackId: track.id, armed: true });
  await agent.call("transport.setPosition", { position: 16 });
  await open(page, { detailCollapsed: true });
  await page.getByRole("button", { name: "Record", exact: true }).click();
  await expect(lane(page, track.id).getByTestId("recording-clip")).toBeVisible({ timeout: 10_000 });
  await sleep(5000);
  await shot(page, "recording");
  await agent.call("transport.stop", {});
});

test("versions", async ({ page }) => {
  await newProject();
  await agent.call("version.save", { name: "First full mix" });
  await agent.call("mixer.setVolume", { trackId: song.lead, volumeDb: -9 });
  await agent.call("track.setMute", { trackId: song.chords, muted: true });
  await agent.call("version.save", { name: "Louder hook", note: "Hook up 4 dB, no chords" });
  await agent.call("version.setAB", { a: "v1", b: "v2" });
  await open(page, { detailHeight: 300, bottomView: "versions", browserCollapsed: true });
  await page.getByLabel("From", { exact: true }).selectOption({ label: "v1 · First full mix" });
  await page.getByRole("button", { name: "Show differences" }).click();
  await expect(page.getByTestId("version-diff")).toBeVisible();
  await shot(page, "versions", [page.getByTestId("detail-panel")]);
});

test("export", async ({ page }) => {
  await newProject();
  await open(page);
  await page.keyboard.press("Control+Shift+R");
  const dialog = page.getByRole("dialog");
  await dialog.getByLabel("Output file").fill("C:\\Users\\Me\\Music\\Night Drive.wav");
  await shot(page, "export", [dialog]);
});

test("preferences", async ({ page }) => {
  await newProject();
  await open(page);
  await page.keyboard.press("Control+,");
  const dialog = page.getByRole("dialog");
  await expect(dialog.getByText("Overall latency")).toBeVisible();
  await shot(page, "preferences", [dialog]);
});

test("connect AI", async ({ page }) => {
  await newProject();
  // What the app answers on Windows; the engine of this run is on Linux.
  await page.routeWebSocket(engineUrl, (ws) => {
    const server = ws.connectToServer();
    const asked = new Set<unknown>();
    ws.onMessage((message) => {
      const request = JSON.parse(String(message)) as { id?: unknown; method?: string };
      if (request.method === "app.getMcpInfo") asked.add(request.id);
      server.send(message);
    });
    server.onMessage((message) => {
      const reply = JSON.parse(String(message)) as { id?: unknown; result?: Record<string, unknown> };
      if (reply.result === undefined || !asked.delete(reply.id)) {
        ws.send(message);
        return;
      }
      const { result } = reply;
      delete result["mcpServerHint"];
      const text = JSON.stringify({ ...reply, result: { ...result, platform: "windows" } });
      const entry = JSON.stringify(result["mcpServerPath"] ?? "").slice(1, -1);
      ws.send(
        entry === "" ? text : text.replaceAll(entry, "C:\\\\Vibe DAW\\\\mcp-server\\\\dist\\\\main.js"),
      );
    });
  });
  await open(page);
  await page.getByRole("button", { name: "Connect AI" }).click();
  const dialog = page.getByRole("dialog");
  await expect(dialog.getByTestId("snippet-claude-desktop")).toBeVisible();
  await shot(page, "connect-ai", [dialog]);
});

test("recovery", async ({ page }) => {
  await newProject();
  for (let step = 0; step < 30; step += 1)
    await agent.call("mixer.setVolume", { trackId: song.lead, volumeDb: -13 + step / 10 });
  await sleep(1500); // the autosave after 25 changes
  agent.close();
  engine.kill("SIGKILL");
  await sleep(500);
  await start();
  await open(page);
  const dialog = page.getByRole("alertdialog");
  await expect(dialog).toBeVisible();
  await shot(page, "recovery", [dialog]);
});
