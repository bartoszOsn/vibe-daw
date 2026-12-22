// T-076: Options > Preferences… (Ctrl/Cmd+,) - the audio device settings and MIDI inputs of the engine. Changes in
// the dialog go through audio.setDevice / midi.setInputEnabled; an agent client checks them with audio.getDevices /
// midi.listInputs. Uses its own engine with --test-devices (ADR-097: "Vibe Test" audio device and the virtual MIDI
// input "Vibe Test MIDI In") and its own temporary HOME, because the device choice is stored in the engine settings
// and the shared engine of the other tests runs without test devices. Screenshot for the report.
import type { ChildProcess } from "node:child_process";
import { mkdirSync, mkdtempSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import type { Page, WebSocketRoute } from "@playwright/test";
import { EngineClient } from "../src/engine/rpcClient";
import { expect, test } from "./fixtures";
import { engineBinary, isolatedEnv, startEngine, stopEngine } from "./global-setup";

const repoRoot = resolve(dirname(fileURLToPath(import.meta.url)), "../..");
const reportDir = resolve(repoRoot, "docs/reports/T-076");
const TEST_MIDI_INPUT = "Vibe Test MIDI In";

test.describe.configure({ mode: "serial" });

let home = "";
let engine: ChildProcess | null = null;
let url = "";
let agent: EngineClient | undefined;

test.beforeAll(async () => {
  test.setTimeout(90_000);
  home = mkdtempSync(join(tmpdir(), "vibe-ui-prefs-"));
  const started = await startEngine(engineBinary(), isolatedEnv(home, { fakeMcpServer: false }), [
    "--test-devices",
  ]);
  started.engine.removeAllListeners("exit");
  engine = started.engine;
  url = `ws://127.0.0.1:${String(started.port)}`;
  const client = new EngineClient(url, { reconnect: false });
  agent = client;
  await client.connect();
});

test.afterAll(async () => {
  // Also after a failed beforeAll (no agent or engine yet): the temporary HOME is always removed.
  try {
    agent?.close();
    if (engine !== null) await stopEngine(engine);
  } finally {
    if (home !== "") rmSync(home, { recursive: true, force: true });
  }
});

function agentClient(): EngineClient {
  if (agent === undefined) throw new Error("the agent client is not connected (beforeAll failed)");
  return agent;
}

async function openUiOn(page: Page, engineUrl: string): Promise<void> {
  await page.goto(`${process.env["VIBE_E2E_UI_URL"] ?? ""}/?engine=${encodeURIComponent(engineUrl)}`);
  await expect(page.getByRole("status", { name: "Engine connection" })).toHaveText("Connected");
}

async function openPreferencesFromMenu(page: Page) {
  await page.getByRole("button", { name: "Options" }).click();
  await page.getByRole("menuitem", { name: /Preferences/ }).click();
  const dialog = page.getByRole("dialog", { name: "Preferences" });
  await expect(dialog).toBeVisible();
  return dialog;
}

async function bufferSize(): Promise<number | undefined> {
  return (await agentClient().call("audio.getDevices", {})).current?.bufferSize;
}

async function testMidiEnabled(): Promise<boolean | undefined> {
  const { inputs } = await agentClient().call("midi.listInputs", {});
  return inputs.find((input) => input.name === TEST_MIDI_INPUT)?.enabled;
}

test("T-076 AC1 changing the buffer size in the dialog is reported by audio.getDevices", async ({ page }) => {
  const before = await agentClient().call("audio.getDevices", {});
  expect(before.current?.type).toBe("Vibe Test");
  const start = before.current?.bufferSize;
  const target = before.bufferSizes.find((size) => size !== start && size >= 128) ?? before.bufferSizes[0];
  if (target === undefined) throw new Error("the test device reports no buffer sizes");
  expect(target).not.toBe(start);

  await openUiOn(page, url);
  const dialog = await openPreferencesFromMenu(page);
  const buffer = dialog.getByLabel("Buffer size");
  await expect(buffer).toHaveValue(String(start));
  await expect(dialog.getByLabel("Driver type")).toHaveValue("Vibe Test");

  await buffer.selectOption(String(target));
  await expect.poll(bufferSize).toBe(target);
  // The dialog shows what the engine reports, with the latency of the new buffer.
  await expect(buffer).toHaveValue(String(target));
  await expect(buffer).toBeEnabled();
  const rate = before.current?.sampleRate ?? 48000;
  const ms = ((target / rate) * 1000).toFixed(1);
  await expect(dialog.getByRole("definition").first()).toHaveText(`${String(target)} samples = ${ms} ms`);
  await expect(dialog.getByRole("alert")).toHaveCount(0);

  mkdirSync(reportDir, { recursive: true });
  await page.screenshot({ path: resolve(reportDir, "preferences-dialog.png") });

  await dialog.getByRole("button", { name: "Close" }).click();
  await expect(dialog).toHaveCount(0);
});

test("T-076 AC2 enabling the virtual MIDI input updates midi.listInputs", async ({ page }) => {
  await agentClient()
    .call("midi.listInputs", {})
    .then(async ({ inputs }) => {
      const input = inputs.find((entry) => entry.name === TEST_MIDI_INPUT);
      if (input === undefined) throw new Error(`${TEST_MIDI_INPUT} is missing from midi.listInputs`);
      if (input.enabled) await agentClient().call("midi.setInputEnabled", { id: input.id, enabled: false });
    });
  expect(await testMidiEnabled()).toBe(false);

  await openUiOn(page, url);
  // Ctrl+, (Cmd+, on macOS) opens the dialog too.
  await page.locator("body").press("Control+Comma");
  const dialog = page.getByRole("dialog", { name: "Preferences" });
  await expect(dialog).toBeVisible();

  const toggle = dialog.getByRole("checkbox", { name: TEST_MIDI_INPUT });
  await expect(toggle).not.toBeChecked();
  await toggle.check();
  await expect.poll(testMidiEnabled).toBe(true);
  await expect(toggle).toBeChecked();

  await toggle.uncheck();
  await expect.poll(testMidiEnabled).toBe(false);
  await expect(toggle).not.toBeChecked();

  // A change made by the agent shows after Rescan.
  const { inputs } = await agentClient().call("midi.listInputs", {});
  const id = inputs.find((entry) => entry.name === TEST_MIDI_INPUT)?.id ?? "";
  await agentClient().call("midi.setInputEnabled", { id, enabled: true });
  await dialog.getByRole("button", { name: "Rescan" }).click();
  await expect(toggle).toBeChecked();
});

test("T-076 a keyboard change keeps the focus on the changed control", async ({ page }) => {
  const { bufferSizes } = await agentClient().call("audio.getDevices", {});
  const sizes = [...bufferSizes].sort((a, b) => a - b);
  const [first, second, third] = sizes;
  if (first === undefined || second === undefined || third === undefined) {
    throw new Error("the test device reports fewer than three buffer sizes");
  }
  await agentClient().call("audio.setDevice", { bufferSize: first });

  await openUiOn(page, url);
  const dialog = await openPreferencesFromMenu(page);
  const buffer = dialog.getByLabel("Buffer size");
  await expect(buffer).toHaveValue(String(first));
  await expect(buffer).toBeEnabled();
  await buffer.focus();
  await page.keyboard.press("ArrowDown");
  await expect.poll(bufferSize).toBe(second);
  await expect(buffer).toBeEnabled();
  await expect(buffer).toBeFocused();
  // The next key changes the buffer again (it is not used up to bring the focus back into the dialog).
  await page.keyboard.press("ArrowDown");
  await expect.poll(bufferSize).toBe(third);
  await expect(buffer).toBeFocused();
});

test("T-076 a dropped connection closes the dialog and it does not come back on reconnect", async ({
  page,
}) => {
  // The UI's engine socket goes through Playwright, so the test can cut it (as in interactionPolish.spec.ts).
  let offline = false;
  const open = new Map<WebSocketRoute, WebSocketRoute>();
  await page.routeWebSocket(url, (ws) => {
    if (offline) {
      void ws.close();
      return;
    }
    const server = ws.connectToServer();
    open.set(ws, server);
    ws.onClose(() => {
      open.delete(ws);
      void server.close();
    });
  });

  await openUiOn(page, url);
  const dialog = await openPreferencesFromMenu(page);
  await expect(dialog.getByLabel("Buffer size")).toBeEnabled();

  offline = true;
  for (const [ws, server] of open) {
    void ws.close();
    void server.close();
  }
  open.clear();
  const status = page.getByRole("status", { name: "Engine connection" });
  await expect(status).not.toHaveText("Connected");
  await expect(dialog).toHaveCount(0);

  offline = false;
  await expect(status).toHaveText("Connected", { timeout: 15_000 });
  await expect(page.getByRole("button", { name: "Options" })).toBeEnabled();
  await expect(dialog).toHaveCount(0);
});

test("T-076 a read-only connection shows the settings disabled and the engine refuses changes", async ({
  page,
}) => {
  const start = await bufferSize();
  const { bufferSizes } = await agentClient().call("audio.getDevices", {});
  const target = bufferSizes.find((size) => size !== start);
  if (target === undefined || start === undefined) throw new Error("the test device reports no buffer sizes");
  const readUrl = `${url}/?access=read`;

  // A read-only connection (T-024): the dialog shows the engine's values with every setting disabled.
  await openUiOn(page, readUrl);
  await page.locator("body").press("Control+Comma");
  const dialog = page.getByRole("dialog", { name: "Preferences" });
  const buffer = dialog.getByLabel("Buffer size");
  await expect(buffer).toHaveValue(String(start));
  await expect(buffer).toBeDisabled();
  await expect(dialog.getByLabel("Driver type")).toBeDisabled();
  await expect(dialog.getByRole("checkbox", { name: TEST_MIDI_INPUT })).toBeDisabled();
  await expect(dialog.getByText("Read-only connection")).toBeVisible();
  // Reading again still works.
  await expect(dialog.getByRole("button", { name: "Rescan" })).toBeEnabled();

  // The engine itself refuses the change on such a connection, whatever the client does.
  const reader = new EngineClient(readUrl, { reconnect: false });
  await reader.connect();
  try {
    await expect(reader.call("audio.setDevice", { bufferSize: target })).rejects.toThrow();
    const { inputs } = await reader.call("midi.listInputs", {});
    const input = inputs.find((entry) => entry.name === TEST_MIDI_INPUT);
    if (input === undefined) throw new Error(`${TEST_MIDI_INPUT} is missing from midi.listInputs`);
    await expect(
      reader.call("midi.setInputEnabled", { id: input.id, enabled: !input.enabled }),
    ).rejects.toThrow();
    expect(await testMidiEnabled()).toBe(input.enabled);
  } finally {
    reader.close();
  }
  expect(await bufferSize()).toBe(start);
});
