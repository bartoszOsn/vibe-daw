// T-085: File > Export Audio… - the dialog sends export.audio with the chosen settings; the written WAV and MP3
// files are inspected here (WAV fmt/data chunks, MP3 frame headers and the ID3v2.3 title/artist), and errors are
// shown in the dialog.
import { existsSync, mkdirSync, mkdtempSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import type { Page } from "@playwright/test";
import type { EngineClient } from "../src/engine/rpcClient";
import { expect, openUi, test } from "./fixtures";

const screenshotDir = resolve(
  dirname(fileURLToPath(import.meta.url)),
  "..",
  "..",
  "docs",
  "reports",
  "T-085",
);

let tempRoot = "";
test.beforeAll(() => {
  // The engine runs on this machine, so it can read and write here.
  tempRoot = mkdtempSync(join(tmpdir(), "vibe-e2e-t085-"));
});
test.afterAll(() => {
  rmSync(tempRoot, { recursive: true, force: true });
});

/** Writes a mono 16-bit 48 kHz WAV of `seconds` (a sine at -12 dBFS), returns its path. */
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

/** A saved project "<name>.vibe" in its own folder under tempRoot, with 2 s of audio from beat 0 (120 BPM). */
async function savedProjectWithAudio(agent: EngineClient, name: string): Promise<{ folder: string }> {
  const folder = join(tempRoot, name);
  mkdirSync(folder, { recursive: true });
  await agent.call("transport.setTempo", { tempoBpm: 120 });
  const { track } = await agent.call("track.create", { kind: "audio", name: "Tone" });
  await agent.call("clip.importAudio", { trackId: track.id, filePath: writeWav(`${name}.wav`, 2), start: 0 });
  await agent.call("project.save", { path: join(folder, `${name}.vibe`) });
  return { folder };
}

interface WavInfo {
  formatTag: number;
  channels: number;
  sampleRate: number;
  bitsPerSample: number;
  dataBytes: number;
}

/** Reads the fmt and data chunks of a RIFF/WAVE file. */
function readWavInfo(path: string): WavInfo {
  const file = readFileSync(path);
  expect(file.toString("ascii", 0, 4)).toBe("RIFF");
  expect(file.toString("ascii", 8, 12)).toBe("WAVE");
  let offset = 12;
  let fmt: Omit<WavInfo, "dataBytes"> | null = null;
  let dataBytes: number | null = null;
  while (offset + 8 <= file.length) {
    const id = file.toString("ascii", offset, offset + 4);
    const size = file.readUInt32LE(offset + 4);
    const body = offset + 8;
    if (id === "fmt ") {
      fmt = {
        formatTag: file.readUInt16LE(body),
        channels: file.readUInt16LE(body + 2),
        sampleRate: file.readUInt32LE(body + 4),
        bitsPerSample: file.readUInt16LE(body + 14),
      };
    } else if (id === "data") {
      dataBytes = size;
    }
    offset = body + size + (size % 2);
  }
  if (fmt === null || dataBytes === null) throw new Error(`${path}: no fmt or data chunk`);
  return { ...fmt, dataBytes };
}

interface Mp3Info {
  /** ID3v2 text frames (id -> text). */
  tags: Record<string, string>;
  /** Bit rate (kbit/s) and sample rate (Hz) of the first MPEG audio frames after the tag. */
  frames: { bitrate: number; sampleRate: number }[];
}

const MPEG1_LAYER3_BITRATES = [0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320];
const MPEG1_SAMPLE_RATES = [44100, 48000, 32000];

function syncsafe(file: Buffer, offset: number): number {
  return (
    ((file[offset] ?? 0) << 21) |
    ((file[offset + 1] ?? 0) << 14) |
    ((file[offset + 2] ?? 0) << 7) |
    (file[offset + 3] ?? 0)
  );
}

/** Decodes an ID3v2 text frame body (encoding byte, then text). */
function id3Text(body: Buffer): string {
  const encoding = body[0];
  const text = body.subarray(1);
  if (encoding === 1) {
    // UTF-16 with BOM.
    const bigEndian = text[0] === 0xfe && text[1] === 0xff;
    const content = Buffer.from(text.subarray(2));
    if (bigEndian) content.swap16();
    return content.toString("utf16le").replace(/\0+$/, "");
  }
  return text.toString(encoding === 3 ? "utf8" : "latin1").replace(/\0+$/, "");
}

/** Reads the ID3v2.3 tag and the headers of the first few MPEG-1 Layer III frames. */
function readMp3Info(path: string): Mp3Info {
  const file = readFileSync(path);
  const tags: Record<string, string> = {};
  let offset = 0;
  if (file.toString("latin1", 0, 3) === "ID3") {
    expect(file[3]).toBe(3); // ID3v2.3
    const tagSize = syncsafe(file, 6);
    let frame = 10;
    while (frame + 10 <= 10 + tagSize) {
      const id = file.toString("latin1", frame, frame + 4);
      if (!/^[A-Z0-9]{4}$/.test(id)) break; // padding
      const size = file.readUInt32BE(frame + 4); // v2.3: plain 32-bit size
      if (id.startsWith("T")) tags[id] = id3Text(file.subarray(frame + 10, frame + 10 + size));
      frame += 10 + size;
    }
    offset = 10 + tagSize;
  }
  const frames: Mp3Info["frames"] = [];
  while (frames.length < 4 && offset + 4 <= file.length) {
    const header = file.readUInt32BE(offset);
    // Sync (11 bits), MPEG-1 (version bits 11), Layer III (layer bits 01).
    if (
      (header & 0xffe00000) >>> 0 !== 0xffe00000 ||
      ((header >>> 19) & 3) !== 3 ||
      ((header >>> 17) & 3) !== 1
    )
      throw new Error(`${path}: no MPEG-1 Layer III frame at byte ${String(offset)}`);
    const bitrate = MPEG1_LAYER3_BITRATES[(header >>> 12) & 0xf] ?? 0;
    const sampleRate = MPEG1_SAMPLE_RATES[(header >>> 10) & 3] ?? 0;
    const padding = (header >>> 9) & 1;
    frames.push({ bitrate, sampleRate });
    offset += Math.floor((144 * bitrate * 1000) / sampleRate) + padding;
  }
  return { tags, frames };
}

async function openExportDialog(page: Page): Promise<ReturnType<Page["getByRole"]>> {
  await page
    .getByRole("navigation", { name: "Application menu" })
    .getByRole("button", { name: "File" })
    .click();
  await page.getByRole("menu", { name: "File" }).getByRole("menuitem", { name: "Export Audio…" }).click();
  const dialog = page.getByRole("dialog", { name: "Export audio" });
  await expect(dialog).toBeVisible();
  return dialog;
}

test("T-085 AC1 exporting through the dialog creates a WAV and an MP3 with the chosen settings", async ({
  page,
  agent,
}) => {
  const { folder } = await savedProjectWithAudio(agent, "Export Song");
  // Watch the UI's own export.audio requests: only the chosen format's parameters are sent (ADR-103).
  const sent: Record<string, unknown>[] = [];
  page.on("websocket", (socket) => {
    socket.on("framesent", ({ payload }) => {
      if (typeof payload !== "string") return;
      const message = JSON.parse(payload) as { method?: string; params?: Record<string, unknown> };
      if (message.method === "export.audio" && message.params !== undefined) sent.push(message.params);
    });
  });
  await openUi(page);

  // WAV: 16-bit, 44.1 kHz, dither, custom range beats 0-4 (2 s at 120 BPM).
  let dialog = await openExportDialog(page);
  const pathField = dialog.getByRole("textbox", { name: "Output file" });
  const wavPath = join(folder, "Export Song.wav");
  await expect(pathField).toHaveValue(wavPath); // default: next to the project folder
  await expect(dialog.getByRole("radio", { name: "WAV" })).toBeChecked();
  await dialog.getByLabel("Sample rate").selectOption("44100");
  await dialog.getByLabel("Bit depth").selectOption("16");
  await dialog.getByRole("checkbox", { name: "Dither" }).check();
  await dialog.getByRole("radio", { name: "Custom" }).check();
  await dialog.getByRole("spinbutton", { name: "Start (beats)" }).fill("0");
  await dialog.getByRole("spinbutton", { name: "End (beats)" }).fill("4");
  await dialog.getByRole("button", { name: "Export", exact: true }).click();

  const result = dialog.getByRole("status", { name: "Export result" });
  await expect(result).toContainText(`Exported to ${wavPath}`, { timeout: 60_000 });
  await expect(result).toContainText("Length 0:02.000");
  await expect(result).toContainText(/Peak -\d+\.\d dBFS/);
  await expect(result).toContainText("16-bit WAV, 44.1 kHz, dithered");
  const wav = readWavInfo(wavPath);
  expect([1, 0xfffe]).toContain(wav.formatTag);
  expect(wav).toMatchObject({ channels: 2, sampleRate: 44100, bitsPerSample: 16, dataBytes: 88200 * 2 * 2 });

  // MP3 with the same dialog ("Export again"): 192 kbps, 48 kHz, the whole song, normalized, ID3 title/artist.
  await dialog.getByRole("button", { name: "Export again" }).click();
  await dialog.getByRole("radio", { name: "MP3" }).check();
  const mp3Path = join(folder, "Export Song.mp3");
  await expect(pathField).toHaveValue(mp3Path); // the extension follows the format
  await expect(dialog.getByLabel("Bit depth")).toHaveCount(0);
  await dialog.getByLabel("Sample rate").selectOption("48000");
  await dialog.getByLabel("Bit rate").selectOption("192");
  await dialog.getByRole("textbox", { name: "Title" }).fill("Żółw Song");
  await dialog.getByRole("textbox", { name: "Artist" }).fill("The Vibes");
  await dialog.getByRole("radio", { name: "Whole song" }).check();
  await dialog.getByRole("checkbox", { name: /Normalize/ }).check();
  await page.screenshot({ path: join(screenshotDir, "export-dialog-mp3-settings.png") });
  await dialog.getByRole("button", { name: "Export", exact: true }).click();
  await expect(result).toContainText(`Exported to ${mp3Path}`, { timeout: 60_000 });
  await expect(result).toContainText("Length 0:02.000");
  await expect(result).toContainText("Peak -0.1 dBFS");
  await expect(result).toContainText("MP3 192 kbps, 48 kHz");
  await expect(result).toContainText("normalized +");
  await page.screenshot({ path: join(screenshotDir, "export-dialog-result.png") });

  const mp3 = readMp3Info(mp3Path);
  expect(mp3.tags).toEqual({ TIT2: "Żółw Song", TPE1: "The Vibes" });
  expect(mp3.frames).toHaveLength(4);
  for (const frame of mp3.frames.slice(1)) expect(frame).toEqual({ bitrate: 192, sampleRate: 48000 });
  expect(mp3.frames[0]?.sampleRate).toBe(48000);

  expect(sent).toEqual([
    {
      path: wavPath,
      format: "wav",
      sampleRate: 44100,
      bitDepth: "16",
      dither: true,
      start: 0,
      end: 4,
      normalize: false,
    },
    {
      path: mp3Path,
      format: "mp3",
      sampleRate: 48000,
      bitrate: 192,
      title: "Żółw Song",
      artist: "The Vibes",
      range: "song",
      normalize: true,
    },
  ]);

  // Close; reopening (Ctrl+Shift+R) keeps the last settings for this project.
  await dialog.getByRole("button", { name: "Close" }).click();
  await expect(dialog).toBeHidden();
  await page.keyboard.press("Control+Shift+R");
  dialog = page.getByRole("dialog", { name: "Export audio" });
  await expect(dialog).toBeVisible();
  await expect(dialog.getByRole("radio", { name: "MP3" })).toBeChecked();
  await expect(dialog.getByRole("textbox", { name: "Output file" })).toHaveValue(mp3Path);
  await dialog.getByRole("button", { name: "Cancel" }).click();
  await expect(dialog).toBeHidden();
  await expect(page.locator(".statusbar-error")).toHaveCount(0);
});

test("T-085 AC2 an export error is shown to the user in the dialog", async ({ page, agent }) => {
  await openUi(page);

  // A never-saved project has no default path; the dialog asks for one before sending anything.
  const dialog = await openExportDialog(page);
  const pathField = dialog.getByRole("textbox", { name: "Output file" });
  await expect(pathField).toHaveValue("");
  await dialog.getByRole("button", { name: "Export", exact: true }).click();
  await expect(dialog.getByRole("alert")).toHaveText("Enter the path of the file to write.");

  // The engine refuses the song range of an empty project: its message is shown.
  const emptyPath = join(tempRoot, "empty.wav");
  await pathField.fill(emptyPath);
  await dialog.getByRole("button", { name: "Export", exact: true }).click();
  await expect(dialog.getByRole("alert")).toContainText("Export failed:");
  expect(existsSync(emptyPath)).toBe(false);

  // A folder that does not exist: io_error from the engine, shown in the dialog, which stays open for a fix.
  await agent.call("transport.setTempo", { tempoBpm: 120 });
  const { track } = await agent.call("track.create", { kind: "audio", name: "Tone" });
  await agent.call("clip.importAudio", { trackId: track.id, filePath: writeWav("error.wav", 1), start: 0 });
  const missing = join(tempRoot, "no such folder", "song.wav");
  await pathField.fill(missing);
  await dialog.getByRole("button", { name: "Export", exact: true }).click();
  const alert = dialog.getByRole("alert");
  await expect(alert).toContainText("Export failed:");
  await expect(alert).toContainText("no such folder");
  await page.screenshot({ path: join(screenshotDir, "export-dialog-error.png") });
  expect(existsSync(missing)).toBe(false);
  await expect(dialog).toBeVisible();
  // The controls were disabled during the export; after the error, focus is back on the path field.
  await expect(pathField).toBeFocused();

  // A path whose extension does not match the format is refused too.
  await pathField.fill(join(tempRoot, "song.mp3"));
  await dialog.getByRole("button", { name: "Export", exact: true }).click();
  await expect(alert).toContainText("Export failed:");
  expect(existsSync(join(tempRoot, "song.mp3"))).toBe(false);

  // A custom range that ends before it starts is caught before sending.
  await pathField.fill(join(tempRoot, "fixed.wav"));
  await dialog.getByRole("radio", { name: "Custom" }).check();
  await dialog.getByRole("spinbutton", { name: "Start (beats)" }).fill("4");
  await dialog.getByRole("spinbutton", { name: "End (beats)" }).fill("2");
  await dialog.getByRole("button", { name: "Export", exact: true }).click();
  await expect(alert).toHaveText("The range end must be a number of beats after the start.");

  // Fixed: the export succeeds and the error is gone. A file name typed without an extension gets the
  // format's extension, as in the native save dialog.
  await pathField.fill(join(tempRoot, "fixed"));
  await dialog.getByRole("radio", { name: "Whole song" }).check();
  await expect(alert).toHaveCount(0);
  await dialog.getByRole("button", { name: "Export", exact: true }).click();
  await expect(dialog.getByRole("status", { name: "Export result" })).toContainText(
    `Exported to ${join(tempRoot, "fixed.wav")}`,
    { timeout: 60_000 },
  );
  expect(existsSync(join(tempRoot, "fixed.wav"))).toBe(true);
});

test("T-085 Browse… uses the desktop app's native save dialog when the bridge offers it", async ({
  page,
  agent,
}) => {
  const { folder } = await savedProjectWithAudio(agent, "Native Song");
  const chosen = join(folder, "Chosen Name.mp3");
  await page.addInitScript((answer: string) => {
    const calls: unknown[][] = [];
    Object.assign(window, { __exportCalls: calls });
    window.vibeNative = {
      version: 1,
      ping: (nonce) => Promise.resolve({ pong: nonce ?? "", app: "mock", version: "0" }),
      chooseAudioFile: () => Promise.resolve(null),
      chooseProjectToOpen: () => Promise.resolve(null),
      chooseProjectSaveLocation: () => Promise.resolve(null),
      chooseExportLocation: (suggested, format) => {
        calls.push([suggested, format]);
        return Promise.resolve(answer);
      },
      onFilesDropped: () => () => undefined,
    };
  }, chosen);
  await openUi(page);

  const dialog = await openExportDialog(page);
  await dialog.getByRole("radio", { name: "MP3" }).check();
  await dialog.getByRole("button", { name: "Browse…" }).click();
  await expect(dialog.getByRole("textbox", { name: "Output file" })).toHaveValue(chosen);
  expect(
    await page.evaluate(() => (window as unknown as { __exportCalls: unknown[][] }).__exportCalls),
  ).toEqual([[join(folder, "Native Song.mp3"), "mp3"]]);
  await dialog.getByRole("button", { name: "Export", exact: true }).click();
  await expect(dialog.getByRole("status", { name: "Export result" })).toContainText(`Exported to ${chosen}`, {
    timeout: 60_000,
  });
  expect(readMp3Info(chosen).frames[1]).toEqual({ bitrate: 320, sampleRate: 48000 });
});

test("T-085 without a bridge there is no Browse… button, and Escape closes the dialog", async ({ page }) => {
  await openUi(page);
  const dialog = await openExportDialog(page);
  await expect(dialog.getByRole("button", { name: "Browse…" })).toHaveCount(0);
  await page.keyboard.press("Escape");
  await expect(dialog).toBeHidden();
});

test("T-085 Ctrl/Cmd+Shift+R never hard-reloads, also in a text field or inside a dialog", async ({
  page,
}) => {
  await openUi(page);
  await page.evaluate(() => Object.assign(window, { __notReloaded: true }));
  // True when a cancelable Ctrl+Shift+R (or Cmd+Shift+R) keydown on the focused element is cancelled.
  const chordCancelled = (meta: boolean): Promise<boolean> =>
    page.evaluate((useMeta: boolean) => {
      const target = document.activeElement ?? document.body;
      const event = new KeyboardEvent("keydown", {
        key: "R",
        code: "KeyR",
        ctrlKey: !useMeta,
        metaKey: useMeta,
        shiftKey: true,
        bubbles: true,
        cancelable: true,
      });
      return !target.dispatchEvent(event);
    }, meta);
  const notReloaded = (): Promise<unknown> =>
    page.evaluate(() => (window as unknown as { __notReloaded?: boolean }).__notReloaded);
  const exportDialog = page.getByRole("dialog", { name: "Export audio" });

  // In a text field (the tempo field): no reload, and no dialog either (the keys were aimed at the field).
  const tempo = page.getByRole("group", { name: "Transport" }).getByLabel("Tempo");
  await tempo.focus();
  expect(await chordCancelled(false)).toBe(true);
  expect(await chordCancelled(true)).toBe(true);
  await page.keyboard.press("Control+Shift+R");
  await expect(tempo).toBeFocused();
  await expect(exportDialog).toHaveCount(0);
  expect(await notReloaded()).toBe(true);

  // Inside a dialog (whose own key handler stops the event before it bubbles to the window).
  const dialog = await openExportDialog(page);
  const pathField = dialog.getByRole("textbox", { name: "Output file" });
  await pathField.focus();
  expect(await chordCancelled(false)).toBe(true);
  await page.keyboard.press("Control+Shift+R");
  await dialog.getByRole("radio", { name: "WAV" }).focus();
  expect(await chordCancelled(true)).toBe(true);
  await page.keyboard.press("Control+Shift+R");
  await expect(page.getByRole("dialog")).toHaveCount(1);
  expect(await notReloaded()).toBe(true);
});
