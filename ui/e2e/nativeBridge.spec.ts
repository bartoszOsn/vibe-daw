// T-035: the desktop bridge window.vibeNative. In the desktop app it is defined by app/bridge/vibeNativeBridge.js
// (injected into the WebView); here it is
//  - a plain mock (AC1): Open, Save As and Import audio use its dialogs, and a dropped file on an audio track is
//    imported with clip.importAudio;
//  - the real bridge script on top of a fake JUCE backend (window.__JUCE__.backend, same low-level protocol as
//    JUCE 8's WebBrowserComponent): ping, a dialog and a drop round-trip through "native functions" and events.
// Without a bridge (plain browser) the path dialogs are used: ui/e2e/audioClips.spec.ts, projectFiles.spec.ts.
import { mkdtempSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import type { Page } from "@playwright/test";
import type { Clip, Project } from "@vibe-daw/schema";
import type { EngineClient } from "../src/engine/rpcClient";
import type { NativeFileDrop } from "../src/shell/vibeNative";
import { expect, openUi, test } from "./fixtures";

const bridgeScript = resolve(
  dirname(fileURLToPath(import.meta.url)),
  "..",
  "..",
  "app",
  "bridge",
  "vibeNativeBridge.js",
);

let tempRoot = "";
test.beforeAll(() => {
  // The engine runs on this machine, so it can read and write here.
  tempRoot = mkdtempSync(join(tmpdir(), "vibe-e2e-t035-"));
});
test.afterAll(() => {
  rmSync(tempRoot, { recursive: true, force: true });
});

test.afterEach(async ({ page }) => {
  // No path dialog of the browser fallback may have been shown.
  await expect(page.getByRole("dialog")).toHaveCount(0);
});

/** Writes a mono 16-bit 48 kHz WAV of `seconds` (a quiet sine), returns its path. */
function writeWav(name: string, seconds: number): string {
  const sampleRate = 48000;
  const frames = Math.round(seconds * sampleRate);
  const buffer = Buffer.alloc(44 + frames * 2);
  buffer.write("RIFF", 0, "ascii");
  buffer.writeUInt32LE(36 + frames * 2, 4);
  buffer.write("WAVEfmt ", 8, "ascii");
  buffer.writeUInt32LE(16, 16);
  buffer.writeUInt16LE(1, 20);
  buffer.writeUInt16LE(1, 22);
  buffer.writeUInt32LE(sampleRate, 24);
  buffer.writeUInt32LE(sampleRate * 2, 28);
  buffer.writeUInt16LE(2, 32);
  buffer.writeUInt16LE(16, 34);
  buffer.write("data", 36, "ascii");
  buffer.writeUInt32LE(frames * 2, 40);
  for (let frame = 0; frame < frames; frame++)
    buffer.writeInt16LE(
      Math.round(8000 * Math.sin((2 * Math.PI * 440 * frame) / sampleRate)),
      44 + frame * 2,
    );
  const path = join(tempRoot, name);
  writeFileSync(path, buffer);
  return path;
}

interface MockResults {
  audio: string | null;
  open: string | null;
  save: string | null;
}

interface MockCall {
  method: string;
  args: unknown[];
}

declare global {
  interface Window {
    __mockCalls?: MockCall[];
    __mockResults?: MockResults;
    __mockDrop?: (drop: NativeFileDrop) => void;
  }
}

/** AC1: a plain mock of window.vibeNative that records its calls and returns window.__mockResults. */
async function installMockBridge(page: Page, results: MockResults): Promise<void> {
  await page.addInitScript((initial: MockResults) => {
    const calls: MockCall[] = [];
    const listeners = new Set<(drop: NativeFileDrop) => void>();
    window.__mockCalls = calls;
    window.__mockResults = initial;
    const answer = (method: string, key: keyof MockResults, args: unknown[]): Promise<string | null> => {
      calls.push({ method, args });
      return Promise.resolve(window.__mockResults?.[key] ?? null);
    };
    window.vibeNative = {
      version: 1,
      ping: (nonce) => Promise.resolve({ pong: nonce ?? "", app: "mock", version: "0" }),
      chooseAudioFile: () => answer("chooseAudioFile", "audio", []),
      chooseProjectToOpen: () => answer("chooseProjectToOpen", "open", []),
      chooseProjectSaveLocation: (suggested) => answer("chooseProjectSaveLocation", "save", [suggested]),
      onFilesDropped: (listener) => {
        listeners.add(listener);
        return () => listeners.delete(listener);
      },
    };
    window.__mockDrop = (drop) => {
      for (const listener of listeners) listener(drop);
    };
  }, results);
}

async function mockCalls(page: Page): Promise<MockCall[]> {
  return page.evaluate(() => window.__mockCalls ?? []);
}

async function setMockResults(page: Page, results: Partial<MockResults>): Promise<void> {
  await page.evaluate((update) => {
    window.__mockResults = {
      ...(window.__mockResults ?? { audio: null, open: null, save: null }),
      ...update,
    };
  }, results);
}

async function chooseMenuItem(page: Page, menu: "File" | "Edit", item: string): Promise<void> {
  await page
    .getByRole("navigation", { name: "Application menu" })
    .getByRole("button", { name: menu })
    .click();
  await page.getByRole("menu", { name: menu }).getByRole("menuitem", { name: item }).click();
}

const getProject = (agent: EngineClient): Promise<Project> => agent.call("project.get", {});

async function clipsOf(agent: EngineClient, trackId: string): Promise<readonly Clip[]> {
  const track = (await getProject(agent)).tracks.find((candidate) => candidate.id === trackId);
  if (track === undefined) throw new Error(`track ${trackId} not found`);
  return track.clips;
}

/** A point on the track's lane (left of its header), in page coordinates. */
async function lanePoint(page: Page, trackId: string): Promise<{ x: number; y: number }> {
  const header = await page.getByTestId(`track-header-${trackId}`).boundingBox();
  const row = await page.locator(`li[data-track-id="${trackId}"]`).boundingBox();
  if (row === null || header === null) throw new Error("track row not rendered");
  const x = row.x + 100;
  expect(x).toBeLessThan(header.x);
  return { x, y: row.y + row.height / 2 };
}

test("T-035 AC1 Import audio…, Save As and Open use the mocked window.vibeNative dialogs", async ({
  page,
  agent,
}) => {
  await agent.call("transport.setTempo", { tempoBpm: 120 });
  const { track } = await agent.call("track.create", { kind: "audio", name: "Drums" });
  const wav = writeWav("mocked-import.wav", 2);
  const projectPath = join(tempRoot, "Mocked Song.vibe");
  await installMockBridge(page, { audio: wav, open: null, save: projectPath });
  await openUi(page);

  // Import audio… asks the mock (no path dialog) and imports the path it returned: 2 s at 120 BPM = 4 beats.
  await page.getByTestId(`track-header-${track.id}`).click({ button: "right" });
  await page.getByRole("menuitem", { name: "Import audio…" }).click();
  await expect.poll(async () => (await clipsOf(agent, track.id)).length).toBe(1);
  const [clip] = await clipsOf(agent, track.id);
  expect(clip?.kind).toBe("audio");
  expect(clip?.start).toBe(0);
  expect(clip?.length).toBeCloseTo(4, 6);
  await expect(page.locator(`.clip[data-clip-id="${clip?.id ?? ""}"]`)).toBeVisible();

  // Save As saves where the mock's save dialog points (the project has no folder yet: no suggestion).
  await chooseMenuItem(page, "File", "Save As…");
  await expect.poll(async () => (await getProject(agent)).path).toBe(projectPath);
  expect((await getProject(agent)).dirty).toBe(false);

  // Open: a new (clean) project, then the mock's folder dialog returns the saved project.
  await agent.call("project.new", {});
  await expect(page.getByRole("list", { name: "Tracks" }).getByRole("listitem")).toHaveCount(0);
  await setMockResults(page, { open: projectPath });
  await chooseMenuItem(page, "File", "Open…");
  await expect.poll(async () => (await getProject(agent)).path).toBe(projectPath);
  const reopened = await getProject(agent);
  expect(reopened.tracks.map((t) => t.name)).toEqual(["Drums"]);
  expect(reopened.tracks[0]?.clips).toHaveLength(1);
  await expect(page.getByRole("list", { name: "Tracks" }).getByRole("listitem")).toHaveCount(1);

  // A cancelled dialog (null) changes nothing.
  await setMockResults(page, { audio: null });
  await page.getByTestId(`track-header-${reopened.tracks[0]?.id ?? ""}`).click({ button: "right" });
  await page.getByRole("menuitem", { name: "Import audio…" }).click();
  await expect.poll(async () => (await mockCalls(page)).length).toBe(4);
  expect((await getProject(agent)).tracks[0]?.clips).toHaveLength(1);

  expect((await mockCalls(page)).map((call) => call.method)).toEqual([
    "chooseAudioFile",
    "chooseProjectSaveLocation",
    "chooseProjectToOpen",
    "chooseAudioFile",
  ]);
  expect((await mockCalls(page))[1]?.args).toEqual([null]);
  await expect(page.locator(".statusbar-error")).toHaveCount(0);
});

test("T-035 AC1 dropping a mocked file on an audio track calls clip.importAudio with that path", async ({
  page,
  agent,
}) => {
  await agent.call("transport.setTempo", { tempoBpm: 120 });
  const { track: midi } = await agent.call("track.create", { kind: "midi", name: "Keys" });
  const { track: audio } = await agent.call("track.create", { kind: "audio", name: "Vox" });
  const first = writeWav("dropped-1s.wav", 1);
  const second = writeWav("dropped-3s.wav", 3);
  await installMockBridge(page, { audio: null, open: null, save: null });
  // Watch the UI's own WebSocket traffic: the drop must send clip.importAudio with exactly the dropped path.
  const sent: unknown[] = [];
  page.on("websocket", (socket) => {
    socket.on("framesent", ({ payload }) => {
      if (typeof payload === "string") sent.push(JSON.parse(payload));
    });
  });
  await openUi(page);
  await expect(page.locator(`li[data-track-id="${audio.id}"]`)).toBeVisible();

  // Drop with a position (the shell knows where): on the audio track's lane. Two files go one after another.
  const lane = await lanePoint(page, audio.id);
  await page.evaluate(({ paths, point }) => window.__mockDrop?.({ paths, x: point.x, y: point.y }), {
    paths: [first, second],
    point: lane,
  });
  await expect.poll(async () => (await clipsOf(agent, audio.id)).length).toBe(2);
  const clips = [...(await clipsOf(agent, audio.id))].sort((a, b) => a.start - b.start);
  expect(clips[0]?.start).toBe(0);
  expect(clips[0]?.length).toBeCloseTo(2, 6); // 1 s at 120 BPM
  expect(clips[1]?.start).toBeCloseTo(2, 6);
  expect(clips[1]?.length).toBeCloseTo(6, 6); // 3 s
  const imports = sent.filter(
    (message): message is { method: string; params: { trackId: string; filePath: string } } =>
      typeof message === "object" &&
      message !== null &&
      (message as { method?: unknown }).method === "clip.importAudio",
  );
  expect(imports.map((message) => message.params)).toEqual([
    expect.objectContaining({ trackId: audio.id, filePath: first, start: 0 }),
    expect.objectContaining({ trackId: audio.id, filePath: second }),
  ]);

  // Drop without a position (the WebView took the drop): the last dragover position in the page is used.
  const header = await page.getByTestId(`track-header-${audio.id}`).boundingBox();
  if (header === null) throw new Error("header not rendered");
  await page.evaluate(
    ({ x, y }) => {
      window.dispatchEvent(new DragEvent("dragover", { clientX: x, clientY: y, bubbles: true }));
    },
    { x: header.x + header.width / 2, y: header.y + header.height / 2 },
  );
  await page.evaluate((path) => window.__mockDrop?.({ paths: [path] }), first);
  await expect.poll(async () => (await clipsOf(agent, audio.id)).length).toBe(3);
  await expect(page.locator(".statusbar-error")).toHaveCount(0);

  // Not on an audio track: nothing is imported and the user is told why.
  const midiLane = await lanePoint(page, midi.id);
  await page.evaluate(({ path, point }) => window.__mockDrop?.({ paths: [path], x: point.x, y: point.y }), {
    path: first,
    point: midiLane,
  });
  await expect(page.locator(".statusbar-error")).toContainText("drop audio files on an audio track");
  expect(await clipsOf(agent, midi.id)).toHaveLength(0);

  // A file that is not audio is skipped and reported.
  const lane2 = await lanePoint(page, audio.id);
  await page.evaluate(
    ({ point }) => window.__mockDrop?.({ paths: ["/tmp/notes.txt"], x: point.x, y: point.y }),
    { point: lane2 },
  );
  await expect(page.locator(".statusbar-error")).toContainText("Not an audio file");
  expect(await clipsOf(agent, audio.id)).toHaveLength(3);
});

/** A fake JUCE 8 backend with the same low-level API as WebBrowserComponent's (addEventListener, emitEvent,
    emitByBackend with a JSON string). Native functions answer from `answers`. Like the app (T-096,
    vibe/app/WebViewJson.h), it reads each argument as ASCII JSON text and answers with ASCII JSON text. */
async function installFakeJuceBackend(
  page: Page,
  answers: Record<string, unknown>,
  appInfo: { version: string; channel: string; devTools: boolean } = {
    version: "1.2.3",
    channel: "production",
    devTools: false,
  },
): Promise<void> {
  // T-221: what the app's appInfoScript() sets (app/core/NativeBridge.cpp).
  await page.addInitScript((info) => Object.assign(window, { __vibeAppInfo: info }), appInfo);
  await page.addInitScript((native: Record<string, unknown>) => {
    type Listener = (payload: unknown) => void;
    const listeners = new Map<string, Set<Listener>>();
    const invocations: { name: string; params: unknown[]; asciiOnly: boolean }[] = [];
    const backend = {
      addEventListener(eventId: string, fn: Listener) {
        if (!listeners.has(eventId)) listeners.set(eventId, new Set());
        listeners.get(eventId)?.add(fn);
        return [eventId, fn];
      },
      emitByBackend(eventId: string, json: string) {
        for (const fn of listeners.get(eventId) ?? []) fn(JSON.parse(json));
      },
      emitEvent(eventId: string, payload: unknown) {
        if (eventId === "vibeEngineLogReady") {
          // T-221: the staging app sends what it kept from before the page loaded.
          const early = { level: "error", time: 0, text: "early żółw", repeats: 0 };
          backend.emitByBackend(
            "vibeEngineLog",
            JSON.stringify(JSON.stringify({ entries: [early], dropped: 0 })),
          );
        }
        if (eventId !== "__juce__invoke") return;
        const { name, params, resultId } = payload as { name: string; params: string[]; resultId: number };
        const asciiOnly = params.every((param) => typeof param === "string" && /^[\x20-\x7e]*$/.test(param));
        const args = params.map((param) => JSON.parse(param) as unknown);
        invocations.push({ name, params: args, asciiOnly });
        const answer =
          name === "vibeNative_ping"
            ? { pong: args[0], app: "Vibe DAW", version: "test" }
            : (native[name] ?? null);
        const result = JSON.stringify(answer).replace(
          /[\u0080-\uffff]/g,
          (character) => `\\u${character.charCodeAt(0).toString(16).padStart(4, "0")}`,
        );
        // Asynchronously, like the real backend (evaluateJavascript from the message thread).
        setTimeout(() => {
          backend.emitByBackend("__juce__complete", JSON.stringify({ promiseId: resultId, result }));
        }, 0);
      },
    };
    Object.assign(window, { __JUCE__: { backend, initialisationData: {} }, __fakeInvocations: invocations });
  }, answers);
  await page.addInitScript({ path: bridgeScript });
}

test("T-035 the real bridge script answers ping, opens a native dialog and forwards drops over JUCE events", async ({
  page,
  agent,
}) => {
  await agent.call("transport.setTempo", { tempoBpm: 120 });
  const { track } = await agent.call("track.create", { kind: "audio", name: "Bass" });
  const wav = writeWav("bridge-import.wav", 2);
  const dropped = writeWav("bridge-drop.wav", 1);
  // Cancel of the save dialog comes back as null (JUCE: void var).
  await installFakeJuceBackend(page, {
    vibeNative_chooseAudioFile: wav,
    vibeNative_chooseExportLocation: "/x/Export.mp3",
  });
  await openUi(page);

  const ping = await page.evaluate(() => window.vibeNative?.ping("hello"));
  expect(ping).toEqual({ pong: "hello", app: "Vibe DAW", version: "test" });
  // T-096: non-ASCII text crosses the bridge as ASCII JSON in both directions and arrives unchanged.
  const unicodePing = await page.evaluate(() => window.vibeNative?.ping("Piosenka żółw — 🎵"));
  expect(unicodePing).toEqual({ pong: "Piosenka żółw — 🎵", app: "Vibe DAW", version: "test" });
  expect(await page.evaluate(() => window.vibeNative?.chooseProjectSaveLocation(null))).toBeNull();
  // T-085: the Export Audio save dialog gets the suggested path and the format.
  expect(await page.evaluate(() => window.vibeNative?.chooseExportLocation?.("/x/Song.wav", "mp3"))).toBe(
    "/x/Export.mp3",
  );
  // The bridge cannot be replaced by page scripts.
  expect(
    await page.evaluate(() => {
      try {
        (window as { vibeNative?: unknown }).vibeNative = undefined;
      } catch {
        // strict-mode assignment to a read-only property
      }
      return typeof window.vibeNative;
    }),
  ).toBe("object");

  // Import audio… goes through the native function.
  await page.getByTestId(`track-header-${track.id}`).click({ button: "right" });
  await page.getByRole("menuitem", { name: "Import audio…" }).click();
  await expect.poll(async () => (await clipsOf(agent, track.id)).length).toBe(1);

  // A drop event from the shell (with a position) imports the dropped file after the first clip.
  const lane = await lanePoint(page, track.id);
  await page.evaluate(
    ({ path, point }) => {
      const juce = (
        window as unknown as { __JUCE__: { backend: { emitByBackend(id: string, json: string): void } } }
      ).__JUCE__;
      // The app sends the drop event as ASCII JSON text (T-096), which JUCE serialises once more.
      juce.backend.emitByBackend(
        "vibeNativeDrop",
        JSON.stringify(JSON.stringify({ paths: [path], x: point.x, y: point.y })),
      );
    },
    { path: dropped, point: lane },
  );
  await expect.poll(async () => (await clipsOf(agent, track.id)).length).toBe(2);
  const clips = [...(await clipsOf(agent, track.id))].sort((a, b) => a.start - b.start);
  expect(clips[1]?.start).toBeCloseTo(4, 6);
  expect(clips[1]?.length).toBeCloseTo(2, 6);

  const invocations = await page.evaluate(
    () =>
      (window as unknown as { __fakeInvocations: { name: string; params: unknown[]; asciiOnly: boolean }[] })
        .__fakeInvocations,
  );
  expect(invocations.find((call) => call.name === "vibeNative_chooseExportLocation")?.params).toEqual([
    "/x/Song.wav",
    "mp3",
  ]);
  expect(invocations.every((call) => call.asciiOnly)).toBe(true);
  expect(invocations.map((call) => call.name)).toEqual([
    "vibeNative_ping",
    "vibeNative_ping",
    "vibeNative_chooseProjectSaveLocation",
    "vibeNative_chooseExportLocation",
    "vibeNative_chooseAudioFile",
  ]);
  await expect(page.locator(".statusbar-error")).toHaveCount(0);
});

/** The items of the Help menu; opens and closes it. */
async function helpItems(page: Page): Promise<string[]> {
  const bar = page.getByRole("navigation", { name: "Application menu" });
  await bar.getByRole("button", { name: "Help" }).click();
  const items = await page.getByRole("menu", { name: "Help" }).getByRole("menuitem").allTextContents();
  await page.keyboard.press("Escape");
  return items;
}

function engineConsoleLines(page: Page): string[] {
  const lines: string[] = [];
  page.on("console", (message) => {
    if (message.text().includes("[engine]")) lines.push(`${message.type()} ${message.text()}`);
  });
  return lines;
}

test("T-221 AC2 AC3 AC4 staging: the Help menu opens DevTools, engine errors are in the console", async ({
  page,
}) => {
  const lines = engineConsoleLines(page);
  await installFakeJuceBackend(
    page,
    { vibeNative_openDevTools: true },
    { version: "1.2.3 (staging)", channel: "staging", devTools: true },
  );
  await openUi(page);

  expect(await helpItems(page)).toEqual(["Developer ToolsF12", "Vibe DAW 1.2.3 (staging)"]);
  await page
    .getByRole("navigation", { name: "Application menu" })
    .getByRole("button", { name: "Help" })
    .click();
  await page.screenshot({ path: "test-results/T-221-help-menu.png" });
  await page.getByRole("menuitem", { name: "Developer Tools" }).click();
  const invoked = () =>
    page.evaluate(() =>
      (window as unknown as { __fakeInvocations: { name: string }[] }).__fakeInvocations.map(
        ({ name }) => name,
      ),
    );
  await expect.poll(invoked).toEqual(["vibeNative_openDevTools"]);

  // T-157: F12 is the page's own shortcut, also while a menu has the keyboard.
  await page.keyboard.press("F12");
  await expect.poll(invoked).toHaveLength(2);
  for (const [index, open] of [
    () => page.getByRole("button", { name: "File" }).click(),
    () => page.getByRole("searchbox").click({ button: "right" }),
  ].entries()) {
    await open();
    await expect(page.getByRole("menu")).toBeVisible();
    await page.keyboard.press("F12");
    await expect.poll(invoked).toHaveLength(3 + index);
    await expect(page.getByRole("menu")).toBeVisible();
    await page.keyboard.press("Escape");
  }
  expect(new Set(await invoked())).toEqual(new Set(["vibeNative_openDevTools"]));

  await page.evaluate(() => {
    const { backend } = (
      window as unknown as { __JUCE__: { backend: { emitByBackend(id: string, json: string): void } } }
    ).__JUCE__;
    const entries = [
      { level: "warning", time: 0, text: "slow", repeats: 2 },
      { level: "error", time: 0, text: "broken", repeats: 0 },
    ];
    backend.emitByBackend("vibeEngineLog", JSON.stringify(JSON.stringify({ entries, dropped: 7 })));
  });
  const time = String.raw`\d\d:\d\d:\d\d\.\d{3}`;
  await expect.poll(() => lines).toHaveLength(4);
  expect(lines[0]).toMatch(new RegExp(`^error \\[engine\\] ${time} early żółw$`));
  expect(lines[1]).toMatch(new RegExp(`^warning \\[engine\\] ${time} slow \\(and 2 more times\\)$`));
  expect(lines[2]).toMatch(new RegExp(`^error \\[engine\\] ${time} broken$`));
  expect(lines[3]).toBe("warning [engine] 7 more messages left out: too many at once");
});

test("T-221 AC2 AC4 production: the version without DevTools; a browser has no Help menu", async ({
  page,
}) => {
  const lines = engineConsoleLines(page);
  // Even if it were offered: a production page does not take it.
  await installFakeJuceBackend(page, {}, { version: "1.2.3", channel: "production", devTools: true });
  await openUi(page);
  expect(await helpItems(page)).toEqual(["Vibe DAW 1.2.3"]);
  expect(await page.evaluate(() => typeof window.vibeNative?.openDevTools)).toBe("undefined");
  // T-157: F12 calls nothing in the app, also while a menu is open.
  await page.keyboard.press("F12");
  await page.getByRole("button", { name: "File" }).click();
  await expect(page.getByRole("menu")).toBeVisible();
  await page.keyboard.press("F12");
  await expect(page.getByRole("menu")).toBeVisible();
  await page.keyboard.press("Escape");
  await expect(page.getByRole("menu")).toHaveCount(0);
  expect(
    await page.evaluate(() => (window as unknown as { __fakeInvocations: unknown[] }).__fakeInvocations),
  ).toEqual([]);
  expect(lines).toEqual([]);

  const browser = await page.context().newPage();
  await openUi(browser);
  await expect(browser.getByRole("navigation", { name: "Application menu" }).getByRole("button")).toHaveText([
    "File",
    "Edit",
    "Options",
  ]);
});
