// T-162: the piano keyboard of every frequency control. AC1 a chosen note sets its frequency in the engine and only the
// frequency is shown; AC2 the octave it opens on, the keyboard, Escape. Also the notes out of range, VST3 plugins, the
// window's edges and everything that closes the popup. Every result is checked in the engine. T-165: a second Enter at the
// moment of the engine's answer, and an agent's changes while the popup is open.
import { mkdirSync } from "node:fs";
import { dirname, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import type { Locator, Page } from "@playwright/test";
import type { EngineClient } from "../src/engine/rpcClient";
import { controllableConnection, engineUrl, expect, openUi, test } from "./fixtures";

const repoRoot = resolve(dirname(fileURLToPath(import.meta.url)), "../..");
const reportDir = resolve(repoRoot, "docs/reports/T-162");

async function screenshot(page: Page, name: string): Promise<void> {
  mkdirSync(reportDir, { recursive: true });
  await page.screenshot({ path: resolve(reportDir, name) });
}

/** A track with one device, selected in the UI. */
async function open(page: Page, agent: EngineClient, pluginId: string, kind: "audio" | "midi" = "audio") {
  const { track } = await agent.call("track.create", { kind, name: "Bus" });
  const { device } = await agent.call(kind === "midi" ? "device.addInstrument" : "device.addEffect", {
    trackId: track.id,
    pluginId,
  });
  await openUi(page);
  await page.getByTestId(`track-header-${track.id}`).click();
  const panel = page.getByRole("group", { name: `${device.name} parameters` });
  await expect(panel).toBeVisible();
  const parameter = async (parameterId: string) =>
    (await agent.call("device.getParameter", { deviceId: device.id, parameterId })).parameter;
  const set = async (parameterId: string, value: number): Promise<void> => {
    const { parameter: result } = await agent.call("device.setParameter", {
      deviceId: device.id,
      parameterId,
      value,
    });
    await expect(page.getByTestId(`parameter-${device.id}-${parameterId}`)).toHaveText(result.text);
  };
  return { trackId: track.id, deviceId: device.id, name: device.name, panel, parameter, set };
}

const opener = (page: Page, label: string): Locator =>
  page.getByRole("button", { name: `${label}: choose a note`, exact: true });
const popup = (page: Page): Locator => page.getByRole("dialog", { name: /: note$/ });
const key = (page: Page, note: string): Locator => popup(page).locator(`[data-note="${note}"]`);
const marked = (page: Page): Locator => popup(page).locator('[data-nearest="true"]');
const newestStep = async (agent: EngineClient) => (await agent.call("edit.getHistory", {})).undoDescription;

async function mark(agent: EngineClient, trackId: string, label: string): Promise<void> {
  const commands = [{ method: "track.rename", params: { trackId, name: label } }];
  await agent.call("edit.batch", { label, commands });
}

test("T-162 AC1 choosing A4 sets 440 Hz and C3 130.81 Hz, one undo step each, and only Hz is shown", async ({
  page,
  agent,
}) => {
  const { trackId, panel, parameter, set } = await open(page, agent, "filter");
  const cutoff = async () => (await parameter("cutoff")).value;
  const slider = panel.getByRole("slider", { name: "Filter Cutoff" });
  await set("cutoff", 300);
  await mark(agent, trackId, "before");
  await opener(page, "Filter Cutoff").click();
  await expect(popup(page)).toBeVisible();

  await key(page, "A4").click();
  await expect.poll(cutoff).toBe(440);
  await expect(slider).toHaveText((await parameter("cutoff")).text);
  await expect(slider).toHaveText(/^440(\.0)? Hz$/);
  await expect(key(page, "A4")).toHaveAttribute("aria-pressed", "true");
  await screenshot(page, "filter-a4.png");

  await popup(page).getByRole("button", { name: "Octave down" }).click();
  await key(page, "C3").click();
  await expect.poll(cutoff).toBe(130.81);
  await expect(slider).toHaveText((await parameter("cutoff")).text);

  // Closed, nothing tells the note any more.
  await key(page, "C3").click();
  await expect(popup(page)).toHaveCount(0);
  await expect(slider).toHaveText(/^130\.8\d* Hz$/);
  await expect(panel).not.toContainText("C3");
  expect(JSON.stringify(await parameter("cutoff"))).not.toContain("C3");

  await agent.call("edit.undo", {});
  expect(await cutoff()).toBe(440);
  await agent.call("edit.undo", {});
  expect(await cutoff()).toBe(300);
  expect(await newestStep(agent)).toBe("before");
});

test("T-162 AC1 it works in the EQ panel, whose curve follows, and a double click on a key closes it", async ({
  page,
  agent,
}) => {
  const { deviceId, name, parameter } = await open(page, agent, "eq");
  const labels = ["lowShelfFreq", "mid1Freq", "mid2Freq", "highShelfFreq"];
  await expect(page.getByRole("button", { name: /: choose a note$/ })).toHaveCount(labels.length);
  for (const id of labels) {
    const { name: parameterName, text } = await parameter(id);
    const slider = page.getByTestId(`parameter-${deviceId}-${id}`);
    await expect(slider).toHaveText(text);
    const number = slider.locator(".value-number");
    expect(await number.evaluate((element) => element.scrollWidth <= element.clientWidth)).toBe(true);
    await opener(page, `${name} ${parameterName}`).click();
    await expect(popup(page)).toBeVisible();
    if (id === "mid1Freq") await screenshot(page, "eq-open.png");
    if (id === "highShelfFreq") await screenshot(page, "eq-out-of-range.png");
    await page.keyboard.press("Escape");
    await expect(popup(page)).toHaveCount(0);
    expect((await parameter(id)).text).toBe(text);
  }
  const curve = page.getByTestId(`eq-curve-${deviceId}`);
  await agent.call("device.setParameter", { deviceId, parameterId: "mid1Gain", value: 9 });
  await agent.call("device.setParameter", { deviceId, parameterId: "mid1Freq", value: 500 });
  const slider = page.getByTestId(`parameter-${deviceId}-mid1Freq`);
  await expect(slider).toHaveAttribute("aria-valuetext", /^500/);
  const before = await curve.getAttribute("d");
  await opener(page, `${name} ${(await parameter("mid1Freq")).name}`).click();
  await key(page, "A4").dblclick();
  await expect(popup(page)).toHaveCount(0);
  await expect.poll(async () => (await parameter("mid1Freq")).value).toBe(440);
  await expect(curve).not.toHaveAttribute("d", before ?? "");
});

test("T-162 only audible frequencies offer it: the synth and drum synth, not the rate of the chorus", async ({
  page,
  agent,
}) => {
  const { panel } = await open(page, agent, "chorus");
  await expect(panel.getByRole("slider", { name: "Chorus Rate" })).toBeVisible();
  await expect(page.getByRole("button", { name: /: choose a note$/ })).toHaveCount(0);

  const drums = await agent.call("track.create", { kind: "midi", name: "Drums" });
  const { device } = await agent.call("device.addInstrument", {
    trackId: drums.track.id,
    pluginId: "drumSynth",
  });
  const { parameters } = await agent.call("device.listParameters", { deviceId: device.id });
  await page.getByTestId(`track-header-${drums.track.id}`).click();
  // The drum synth shows one drum at a time (T-169).
  const pads = page.locator(".drum-pad");
  await expect(pads).toHaveCount(8);
  const frequencies = parameters.filter(({ type }) => type === "frequency");
  let found = 0;
  for (const pad of await pads.all()) {
    await pad.click();
    const drum = (await pad.getAttribute("aria-label"))?.replace(/^Drum Synth (.*) pad$/, "$1 ") ?? "?";
    const expected = frequencies.filter(({ name }) => name.startsWith(drum)).length;
    await expect(page.getByRole("button", { name: /: choose a note$/ })).toHaveCount(expected);
    found += expected;
  }
  expect(found).toBe(frequencies.length);
  await pads.first().click(); // the kick
  // A narrow range: the other keys cannot be chosen.
  const tune = parameters.find(({ id }) => id === "kickTune");
  if (tune?.maxValue === undefined) throw new Error("kickTune has no range");
  await opener(page, `${device.name} ${tune.name}`).click();
  await screenshot(page, "drum-synth-range.png");
  await page.keyboard.press("End");
  const highest = await popup(page).locator(":focus").getAttribute("data-note");
  await expect(popup(page).getByRole("button", { name: "Octave up" })).toBeDisabled();
  const outside = popup(page).locator('.frequency-picker-key[aria-disabled="true"]').last();
  await expect(outside).toBeVisible();
  await outside.click({ force: true });
  await page.keyboard.press("ArrowRight");
  await expect(popup(page).locator(":focus")).toHaveAttribute("data-note", highest ?? "");
  const get = async () =>
    (await agent.call("device.getParameter", { deviceId: device.id, parameterId: "kickTune" })).parameter;
  expect((await get()).value).toBe(tune.value);
  await page.keyboard.press("Enter");
  await expect.poll(async () => (await get()).value).not.toBe(tune.value);
  expect((await get()).value).toBeLessThanOrEqual(tune.maxValue);
});

test("T-162 AC2 it opens on the octave of the value and works by keyboard; Escape restores the value", async ({
  page,
  agent,
}) => {
  const { trackId, parameter, set } = await open(page, agent, "filter");
  const cutoff = async () => (await parameter("cutoff")).value;
  const button = opener(page, "Filter Cutoff");
  const focused = popup(page).locator(":focus");
  for (const [hz, note, octave] of [
    [1000, "B5", "C5"],
    [70, "C#2", "C2"],
    [440, "A4", "C4"],
    [20, "E0", "C0"],
    [20000, "D#10", "C10"],
  ] as const) {
    await set("cutoff", hz);
    await button.click();
    await expect(focused).toHaveAttribute("data-note", note);
    await expect(marked(page)).toHaveAttribute("data-note", note);
    await expect(marked(page)).toHaveAttribute("aria-pressed", String(hz === 440));
    await expect(key(page, octave)).toBeVisible();
    await page.keyboard.press("Escape");
    await expect(popup(page)).toHaveCount(0);
    await expect(button).toBeFocused();
    expect(await cutoff()).toBe(hz);
  }

  await set("cutoff", 1234.56);
  await mark(agent, trackId, "before");
  await page.keyboard.press("Enter"); // the button has the focus
  await expect(focused).toHaveAttribute("data-note", "D#6");
  await page.keyboard.press("ArrowLeft");
  await expect(focused).toHaveAttribute("data-note", "D6");
  await page.keyboard.press("ArrowDown");
  await page.keyboard.press("PageDown"); // past the octaves shown
  await expect(focused).toHaveAttribute("data-note", "D4");
  await page.keyboard.press("ArrowRight");
  await expect(focused).toHaveAttribute("data-note", "D#4");
  expect(await cutoff()).toBe(1234.56); // moving sets nothing
  await page.keyboard.press("Enter");
  await expect.poll(cutoff).toBe(311.13);
  await page.keyboard.press("ArrowUp");
  await page.keyboard.press("Enter");
  await expect.poll(cutoff).toBe(622.25);
  await page.keyboard.press("Delete"); // neither the default nor the device goes
  await page.keyboard.press("Escape");
  await expect(popup(page)).toHaveCount(0);
  await expect(button).toBeFocused();
  await expect.poll(cutoff).toBe(1234.56);

  // Escape is a step of its own: the choices can still be reached.
  for (const hz of [622.25, 311.13, 1234.56]) {
    await agent.call("edit.undo", {});
    expect(await cutoff()).toBe(hz);
  }
  expect(await newestStep(agent)).toBe("before");

  // Enter on the key that is set closes and keeps it, as does Tab.
  await expect(page.getByRole("slider", { name: "Filter Cutoff" })).toHaveAttribute(
    "aria-valuetext",
    /^1234/,
  );
  await page.keyboard.press("Enter");
  await page.keyboard.press("Home");
  await page.keyboard.press("Enter");
  await page.keyboard.press("Enter");
  await expect(popup(page)).toHaveCount(0);
  await expect(button).toBeFocused();
  await expect.poll(cutoff).toBe(20.6);
  await page.keyboard.press("Enter");
  await page.keyboard.press("Tab");
  await expect(popup(page)).toHaveCount(0);
  await expect(button).toBeFocused();
});

test("T-162 Escape without a choice leaves the change an agent made meanwhile, and the mark follows it", async ({
  page,
  agent,
}) => {
  const { parameter, set } = await open(page, agent, "filter");
  await opener(page, "Filter Cutoff").click();
  await set("cutoff", 440);
  await popup(page).getByRole("button", { name: "Octave down" }).click();
  await expect(marked(page)).toHaveAttribute("data-note", "A4");
  await page.keyboard.press("Escape");
  await expect(popup(page)).toHaveCount(0);
  expect((await parameter("cutoff")).value).toBe(440);
});

test("T-162 a refused note says why in the popup, and Escape then sends nothing", async ({ page, agent }) => {
  // The engine gets a frequency it refuses, as from a plugin that cannot reach a note it offers.
  await page.routeWebSocket(engineUrl(), (ws) => {
    const server = ws.connectToServer();
    ws.onMessage((message) => {
      server.send(typeof message === "string" ? message.replace('"value":440', '"value":99999') : message);
    });
  });
  const { trackId, parameter, set } = await open(page, agent, "filter");
  await set("cutoff", 500);
  await mark(agent, trackId, "before");
  await opener(page, "Filter Cutoff").click();
  await key(page, "A4").click();
  // Without "Type a number ...": nothing was typed (T-165).
  await expect(popup(page).getByRole("alert")).toHaveText("Cutoff cannot be set to \u201c440 Hz\u201d.");
  await screenshot(page, "refused.png");
  await page.keyboard.press("ArrowLeft");
  await expect(popup(page).getByRole("alert")).toHaveCount(0);
  await page.keyboard.press("Escape");
  await expect(popup(page)).toHaveCount(0);
  expect((await parameter("cutoff")).value).toBe(500);
  expect(await newestStep(agent)).toBe("before");
});

test("T-162 a VST3 frequency shown in Hz and kHz can be chosen and restored, its rate has no keyboard", async ({
  page,
  agent,
}) => {
  const bin = resolve(repoRoot, process.env["VIBE_ENGINE_BIN"] ?? "build/linux-debug/bin/vibe-engine");
  const folder =
    process.env["VIBE_TEST_TYPES_PLUGINS_DIR"] ??
    resolve(dirname(dirname(bin)), "test-plugins-types", "Debug", "VST3");
  await agent.call("plugins.scan", { paths: [folder] }, { timeoutMs: 60_000 });
  const plugin = (await agent.call("plugins.list", {})).plugins.find(({ name }) => name === "VibeTestTypes");
  if (plugin === undefined) throw new Error("VibeTestTypes was not scanned");
  const { deviceId, panel } = await open(page, agent, plugin.id);
  const cutoff = async () => {
    const { parameters } = await agent.call("device.listParameters", { deviceId });
    const found = parameters.find(({ name }) => name === "Cutoff");
    if (found === undefined) throw new Error("no Cutoff");
    return found;
  };
  const start = await cutoff();
  await expect(panel.getByRole("slider", { name: "VibeTestTypes Rate" })).toBeVisible();
  await expect(page.getByRole("button", { name: /: choose a note$/ })).toHaveCount(1);

  await opener(page, "VibeTestTypes Cutoff").click();
  await expect(marked(page)).toHaveAttribute("data-note", "B5"); // 1.00 kHz
  await key(page, "C6").click();
  await expect.poll(async () => (await cutoff()).text).toBe("1.05 kHz");
  // The plugin rounds its text; the chosen key is marked all the same.
  await expect(key(page, "C6")).toHaveAttribute("aria-pressed", "true");
  await page.keyboard.press("PageDown");
  await page.keyboard.press("PageDown");
  await page.keyboard.press("PageDown");
  // The pointer still rests on the keyboard, but the keys moved.
  await expect(page.getByTestId("frequency-picker-readout")).toHaveText("C3 \u00b7 130.81 Hz");
  await page.keyboard.press("Enter");
  await expect.poll(async () => (await cutoff()).text).toBe("130.81 Hz");
  await expect(panel.getByRole("slider", { name: "VibeTestTypes Cutoff" })).toHaveText("130.81 Hz");
  await expect(key(page, "C3")).toHaveAttribute("aria-pressed", "true");
  await screenshot(page, "vst3.png");
  await page.keyboard.press("Escape");
  await expect.poll(async () => (await cutoff()).normalized).toBe(start.normalized);
});

test("T-162 the number and the default of the control work as before, and the popup stays in the window", async ({
  page,
  agent,
}) => {
  await page.setViewportSize({ width: 900, height: 420 });
  const { deviceId, parameter, set } = await open(page, agent, "filter");
  for (let i = 0; i < 4; i += 1) {
    const { tracks } = await agent.call("project.get", {});
    await agent.call("device.addEffect", { trackId: tracks[0]?.id ?? "", pluginId: "filter" });
  }
  const buttons = page.getByRole("button", { name: "Filter Cutoff: choose a note" });
  await expect(buttons).toHaveCount(5);
  await buttons.last().scrollIntoViewIfNeeded();
  await buttons.last().click();
  const box = await popup(page).boundingBox();
  if (box === null) throw new Error("no popup");
  expect(box.x).toBeGreaterThanOrEqual(0);
  expect(box.y).toBeGreaterThanOrEqual(0);
  expect(box.x + box.width).toBeLessThanOrEqual(900);
  expect(box.y + box.height).toBeLessThanOrEqual(420);
  await screenshot(page, "window-edge.png");
  await buttons.last().click(); // the button closes it, too
  await expect(popup(page)).toHaveCount(0);

  await set("cutoff", 300);
  const slider = page.getByTestId(`parameter-${deviceId}-cutoff`);
  await slider.scrollIntoViewIfNeeded();
  await slider.locator(".value-number").click();
  await expect(page.getByRole("textbox", { name: "Filter Cutoff value" })).toBeFocused();
  await expect(popup(page)).toHaveCount(0);
  await page.keyboard.press("Escape");
  // A double click on the button only opens the popup.
  await buttons.first().dblclick();
  await expect(popup(page)).toBeVisible();
  expect((await parameter("cutoff")).value).toBe(300);
  await page.keyboard.press("Escape");
  await slider.locator(".value-number").dblclick();
  await expect.poll(async () => (await parameter("cutoff")).value).toBe(1000);
});

test("T-162 a click outside, a tab change, scrolling, a removed device and a lost connection close it", async ({
  page,
  agent,
}) => {
  const connection = await controllableConnection(page);
  const { deviceId, panel, parameter } = await open(page, agent, "filter");
  const button = opener(page, "Filter Cutoff");
  const show = async (): Promise<void> => {
    await button.click();
    await expect(popup(page)).toBeVisible();
  };
  await show();
  await key(page, "A5").click();
  await expect.poll(async () => (await parameter("cutoff")).value).toBe(880);
  await panel.getByText("Mode", { exact: true }).click();
  await expect(popup(page)).toHaveCount(0);
  expect((await parameter("cutoff")).value).toBe(880); // kept

  await show();
  await page.keyboard.press("Control+Alt+m");
  await expect(page.getByRole("region", { name: "Mixer" })).toBeVisible();
  await expect(popup(page)).toHaveCount(0);
  await page.getByRole("tab", { name: "Detail" }).click();

  await show();
  await page.locator(".device-list").evaluate((list) => list.dispatchEvent(new Event("scroll")));
  await expect(popup(page)).toHaveCount(0);

  await show();
  connection.setOffline(true);
  await expect(popup(page)).toHaveCount(0);
  await expect(button).toBeDisabled();
  connection.setOffline(false);
  await expect(button).toBeEnabled();
  await expect(popup(page)).toHaveCount(0);

  await show();
  await agent.call("device.remove", { deviceId });
  await expect(popup(page)).toHaveCount(0);
  await expect(page.locator(".statusbar-error")).toHaveCount(0);
});

/** Presses Enter in the page right after its code has handled the answer to the next device.setParameter, before React
    renders the new value. A test cannot hit that moment from outside. */
async function enterOnAnswer(page: Page): Promise<{ arm: () => Promise<void> }> {
  await page.addInitScript(() => {
    const state = window as unknown as { enterArmed?: boolean };
    const ids = new Set<unknown>();
    const send = WebSocket.prototype.send;
    const watched = new WeakSet<WebSocket>();
    WebSocket.prototype.send = function (this: WebSocket, data: string) {
      if (!watched.has(this)) {
        watched.add(this);
        // Registered after the page's own listener, so it runs after that and everything it has started.
        this.addEventListener("message", ({ data: answer }) => {
          const { id } = JSON.parse(String(answer)) as { id?: unknown };
          if (id === undefined || !ids.delete(id) || state.enterArmed !== true) return;
          state.enterArmed = false;
          document.activeElement?.dispatchEvent(
            new KeyboardEvent("keydown", { key: "Enter", bubbles: true, cancelable: true }),
          );
        });
      }
      const { id, method } = JSON.parse(data) as { id: unknown; method: string };
      if (method === "device.setParameter") ids.add(id);
      send.call(this, data);
    };
  });
  return {
    arm: () => page.evaluate(() => void ((window as unknown as { enterArmed?: boolean }).enterArmed = true)),
  };
}

test("T-165 a second Enter at the moment of the engine's answer closes the popup and sets nothing again", async ({
  page,
  agent,
}) => {
  const { arm } = await enterOnAnswer(page);
  const { trackId, parameter, set } = await open(page, agent, "filter");
  await set("cutoff", 300);
  await mark(agent, trackId, "before");
  await opener(page, "Filter Cutoff").click();
  await page.keyboard.press("Home");
  await arm();
  await page.keyboard.press("Enter");
  await expect(popup(page)).toHaveCount(0);
  expect((await parameter("cutoff")).value).toBe(20.6);
  await agent.call("edit.undo", {});
  expect(await newestStep(agent)).toBe("before");
});

test("T-165 Escape restores only what was chosen in the popup, not over an agent's newer change", async ({
  page,
  agent,
}) => {
  const { trackId, parameter, set } = await open(page, agent, "filter");
  const cutoff = async () => (await parameter("cutoff")).value;
  const show = () => opener(page, "Filter Cutoff").click();
  const escape = async (): Promise<void> => {
    await page.keyboard.press("Escape");
    await expect(popup(page)).toHaveCount(0);
  };
  const slider = page.getByRole("slider", { name: "Filter Cutoff", exact: true });

  // The agent's change stays and gets no undo step on top.
  await set("cutoff", 300);
  await show();
  await page.keyboard.press("Home");
  await page.keyboard.press("Enter");
  await expect(key(page, "E0")).toHaveAttribute("aria-pressed", "true");
  await set("cutoff", 2000);
  await mark(agent, trackId, "agent");
  await escape();
  expect(await cutoff()).toBe(2000);
  expect(await newestStep(agent)).toBe("agent");

  // A choice after it: Escape goes back to the agent's value.
  await show();
  await page.keyboard.press("Enter");
  await expect.poll(cutoff).toBe(1975.53);
  await set("cutoff", 500);
  await page.keyboard.press("Home");
  await page.keyboard.press("Enter");
  await expect.poll(cutoff).toBe(20.6);
  await escape();
  await expect.poll(cutoff).toBe(500);

  // The choice was undone, then the agent changed the value: nothing of the popup is left to restore.
  await expect(slider).toHaveAttribute("aria-valuetext", /^500/);
  await show();
  await page.keyboard.press("Home");
  await page.keyboard.press("Enter");
  await expect.poll(cutoff).toBe(20.6);
  await page.keyboard.press("Control+z");
  await expect.poll(cutoff).toBe(500);
  await set("cutoff", 2000);
  await escape();
  expect(await cutoff()).toBe(2000);

  // Undone to an earlier choice of the same popup: Escape still goes back to the start.
  await show();
  for (const [press, hz] of [
    ["Home", 20.6],
    ["ArrowRight", 21.83],
  ] as const) {
    await page.keyboard.press(press);
    await page.keyboard.press("Enter");
    await expect.poll(cutoff).toBe(hz);
  }
  await page.keyboard.press("Control+z");
  await expect(slider).toHaveAttribute("aria-valuetext", /^20\.6/);
  await escape();
  await expect.poll(cutoff).toBe(2000);
});

test("T-165 the popup closes when an agent's new devices push its control out of sight", async ({
  page,
  agent,
}) => {
  const { trackId, parameter } = await open(page, agent, "filter");
  await opener(page, "Filter Cutoff").click();
  await key(page, "A5").click();
  await expect.poll(async () => (await parameter("cutoff")).value).toBe(880);
  for (let i = 0; i < 3; i += 1) {
    await agent.call("device.addEffect", { trackId, pluginId: "eq", index: 0 });
  }
  await expect(opener(page, "Filter Cutoff")).not.toBeInViewport();
  await expect(popup(page)).toHaveCount(0);
  expect((await parameter("cutoff")).value).toBe(880);
});
