// T-190: the transport buttons of a MIDI keyboard. An engine with --test-devices and two further virtual MIDI ports:
// the documented Arturia control port and a second Windows port of the same keyboard. The Preferences list shows which
// ports are controllers and switches them (AC3); a button press shows in the transport bar, a refused record in the
// status bar (AC1).
import type { ChildProcess } from "node:child_process";
import { mkdirSync, mkdtempSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import type { Page } from "@playwright/test";
import type { MidiInput } from "@vibe-daw/schema";
import { EngineClient } from "../src/engine/rpcClient";
import { expect, test, uiUrl } from "./fixtures";
import { engineBinary, isolatedEnv, startEngine, stopEngine } from "./global-setup";

const reportDir = resolve(dirname(fileURLToPath(import.meta.url)), "../../docs/reports/T-190");
const NOTES_PORT = "Vibe Test MIDI In";
const ARTURIA_PORT = "KeyLab Essential 88 mk3 MCU/HUI";
const WINDOWS_PORT = "MIDIIN2 (KeyLab Essential 88 mk";

test.describe.configure({ mode: "serial" });

let home = "";
let engine: ChildProcess | undefined;
let url = "";
let agent: EngineClient | undefined;

test.beforeAll(async () => {
  test.setTimeout(90_000);
  home = mkdtempSync(join(tmpdir(), "vibe-ui-controllers-"));
  const started = await startEngine(engineBinary(), isolatedEnv(home, { fakeMcpServer: false }), [
    "--test-devices",
    "--test-midi-port",
    ARTURIA_PORT,
    "--test-midi-port",
    WINDOWS_PORT,
  ]);
  engine = started.engine;
  url = `ws://127.0.0.1:${String(started.port)}`;
  agent = new EngineClient(url, { reconnect: false });
  await agent.connect();
});

test.afterAll(async () => {
  try {
    agent?.close();
    if (engine !== undefined) await stopEngine(engine);
  } finally {
    if (home !== "") rmSync(home, { recursive: true, force: true });
  }
});

function agentClient(): EngineClient {
  if (agent === undefined) throw new Error("the agent client is not connected (beforeAll failed)");
  return agent;
}

async function openUi(page: Page): Promise<void> {
  await page.goto(`${uiUrl()}/?engine=${encodeURIComponent(url)}`);
  await expect(page.getByRole("status", { name: "Engine connection" })).toHaveText("Connected");
}

async function port(name: string): Promise<MidiInput | undefined> {
  const { inputs } = await agentClient().call("midi.listInputs", {});
  return inputs.find((input) => input.name === name);
}

/** Presses and releases a Mackie Control button (test.injectMidi is a test-only command, not in the schema). */
async function press(name: string, note: number): Promise<void> {
  const untyped = agentClient() as unknown as { call(method: string, params: unknown): Promise<unknown> };
  await untyped.call("test.injectMidi", {
    port: name,
    relative: true,
    events: [
      { sampleTime: 0, bytes: [0x90, note, 127] },
      { sampleTime: 0, bytes: [0x90, note, 0] },
    ],
  });
}

test("T-190 AC1 the buttons of a keyboard work the transport bar, a refused record is explained", async ({
  page,
}) => {
  await expect.poll(() => port(ARTURIA_PORT)).toMatchObject({ controller: true, enabled: false });
  await openUi(page);
  await expect(page.getByRole("button", { name: "Play", exact: true })).toBeEnabled();

  await press(ARTURIA_PORT, 94);
  await expect(page.getByRole("button", { name: "Pause", exact: true })).toBeVisible();
  await press(ARTURIA_PORT, 94);
  await expect(page.getByRole("button", { name: "Play", exact: true })).toBeVisible();
  await press(ARTURIA_PORT, 93); // stop while stopped: to the start
  await expect(page.getByTestId("position-display")).toHaveAttribute("data-position", "0");

  await press(ARTURIA_PORT, 95);
  await expect(page.getByText("Nothing to record: arm a track", { exact: false })).toBeVisible();
});

test("T-190 AC3 Preferences shows the control ports and switches them", async ({ page }) => {
  await expect.poll(() => port(WINDOWS_PORT)).toMatchObject({ controller: true });
  await openUi(page);
  await page.locator("body").press("Control+Comma");
  const dialog = page.getByRole("dialog", { name: "Preferences" });
  const row = (name: string) => dialog.getByRole("listitem").filter({ hasText: name });
  const controller = (name: string) => row(name).getByRole("checkbox", { name: "Controller" });
  const enabled = (name: string) => row(name).getByRole("checkbox", { name });

  for (const name of [ARTURIA_PORT, WINDOWS_PORT]) {
    await expect(controller(name)).toBeChecked();
    await expect(enabled(name)).not.toBeChecked();
  }
  await expect(controller(NOTES_PORT)).not.toBeChecked();
  await expect(enabled(NOTES_PORT)).toBeChecked();
  mkdirSync(reportDir, { recursive: true });
  await page.screenshot({ path: resolve(reportDir, "preferences-midi-controllers.png") });

  // Off: a normal input, its buttons no longer control playback. On again: they do.
  await controller(ARTURIA_PORT).uncheck();
  await expect.poll(() => port(ARTURIA_PORT)).toMatchObject({ controller: false, enabled: true });
  await expect(enabled(ARTURIA_PORT)).toBeChecked();
  await expect(controller(ARTURIA_PORT)).toBeEnabled();
  await press(ARTURIA_PORT, 94);
  await page.waitForTimeout(300);
  expect((await agentClient().call("transport.get", {})).playing).toBe(false);

  await controller(ARTURIA_PORT).check();
  await expect.poll(() => port(ARTURIA_PORT)).toMatchObject({ controller: true, enabled: false });
  await expect(enabled(ARTURIA_PORT)).not.toBeChecked();
  await press(ARTURIA_PORT, 94);
  await expect.poll(async () => (await agentClient().call("transport.get", {})).playing).toBe(true);
  await press(ARTURIA_PORT, 93);
  await expect.poll(async () => (await agentClient().call("transport.get", {})).playing).toBe(false);
  await expect(dialog.getByRole("alert")).toHaveCount(0);
});

test("T-190 AC3 a control port that cannot be opened is shown in the list", async ({ page }) => {
  // The test engine's ports always open: its answer is rewritten.
  const message = "The port could not be opened. Another program may be using it.";
  await page.routeWebSocket(url, (ws) => {
    const server = ws.connectToServer();
    server.onMessage((data) => {
      if (typeof data !== "string") {
        ws.send(data);
        return;
      }
      const parsed = JSON.parse(data) as { result?: { inputs?: MidiInput[] } };
      const inputs = parsed.result?.inputs;
      if (!Array.isArray(inputs)) {
        ws.send(data);
        return;
      }
      for (const input of inputs) if (input.name === ARTURIA_PORT) input.controllerError = message;
      ws.send(JSON.stringify(parsed));
    });
  });
  await openUi(page);
  await page.locator("body").press("Control+Comma");
  const dialog = page.getByRole("dialog", { name: "Preferences" });
  await expect(dialog.getByRole("listitem").filter({ hasText: ARTURIA_PORT })).toContainText(message);
  await expect(dialog.getByText(message)).toHaveCount(1);
  mkdirSync(reportDir, { recursive: true });
  await page.screenshot({ path: resolve(reportDir, "preferences-midi-controller-error.png") });
});
