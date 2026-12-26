// T-161 (review findings): what the shared drag, wheel and typing rules do when something interrupts them: a lost
// connection, another change during a wheel gesture, a release that never arrives, a deleted device or track. Each
// is tested on a mixer fader and on a device parameter where both can meet it; results are checked in the engine.
// T-165: a handle that disappears during its drag while the control lives on, and keys before the engine's answer.
import type { Locator, Page } from "@playwright/test";
import { MAX_WAITING_KEYS } from "../src/controls/useKeysInTurn";
import type { EngineClient } from "../src/engine/rpcClient";
import { controllableConnection, engineUrl, expect, openUi, test } from "./fixtures";
import { expectOneStep, mark } from "./panelHelpers";

interface Control {
  slider: Locator;
  label: string;
  /** The engine's value, in the unit of the slider's aria-valuenow. */
  read: () => Promise<number>;
  /** Another client sets a value. */
  set: (value: number) => Promise<unknown>;
  /** A value to set, and one to type with the value it means. */
  other: number;
  typed: string;
}

/** An audio track "Bus" with a reverb: its fader in the track header and the reverb's Size. */
async function openControls(page: Page, agent: EngineClient) {
  const { track } = await agent.call("track.create", { kind: "audio", name: "Bus" });
  const { device } = await agent.call("device.addEffect", { trackId: track.id, pluginId: "reverb" });
  const { parameters } = await agent.call("device.listParameters", { deviceId: device.id });
  const parameterId = parameters.find(({ name }) => name === "Size")?.id;
  if (parameterId === undefined) throw new Error("Size not found");
  await openUi(page);
  await page.getByTestId(`track-header-${track.id}`).click();
  const fader: Control = {
    slider: page.getByTestId(`track-volume-${track.id}`),
    label: "Bus volume",
    read: async () => (await agent.call("project.get", {})).tracks[0]?.volumeDb ?? Number.NaN,
    set: (volumeDb) => agent.call("mixer.setVolume", { trackId: track.id, volumeDb }),
    other: -20,
    typed: "-12",
  };
  const size: Control = {
    slider: page.getByRole("slider", { name: "Reverb Size", exact: true }),
    label: "Reverb Size",
    read: async () =>
      (await agent.call("device.getParameter", { deviceId: device.id, parameterId })).parameter.normalized,
    set: (normalized) => agent.call("device.setParameter", { deviceId: device.id, parameterId, normalized }),
    other: 0.25,
    typed: "40",
  };
  await expect(size.slider).toBeVisible();
  return { trackId: track.id, deviceId: device.id, fader, size };
}

const connection = (page: Page): Locator => page.getByRole("status", { name: "Engine connection" });
const field = (page: Page, label: string): Locator => page.getByRole("textbox", { name: `${label} value` });
const undoStep = async (agent: EngineClient) => (await agent.call("edit.getHistory", {})).undoDescription;
const shown = async (slider: Locator): Promise<number> => Number(await slider.getAttribute("aria-valuenow"));

/** The control shows what the engine has. */
const expectInStep = (control: Control): Promise<void> =>
  expect(async () => {
    expect(await shown(control.slider)).toBeCloseTo(await control.read(), 4);
  }).toPass({ timeout: 5000 });

async function centre(locator: Locator): Promise<{ x: number; y: number }> {
  const box = await locator.boundingBox();
  if (box === null) throw new Error("control not visible");
  return { x: box.x + box.width / 2, y: box.y + box.height / 2 };
}

/** Presses the button on the control and drags it to the left until the engine has a live value. */
async function startDrag(page: Page, { slider, read }: Control): Promise<{ x: number; y: number }> {
  const before = await read();
  const { x, y } = await centre(slider);
  await page.mouse.move(x, y);
  await page.mouse.down();
  await page.mouse.move(x - 10, y, { steps: 3 });
  await expect.poll(read).not.toBeCloseTo(before, 4);
  return { x: x - 10, y };
}

/** Turns the wheel over the focused control by `notches` up. */
async function wheelUp(page: Page, slider: Locator, notches: number): Promise<void> {
  const { x, y } = await centre(slider);
  await page.mouse.move(x, y);
  await slider.focus();
  for (let i = 0; i < notches; i++) await page.mouse.wheel(0, -100);
}

/** The gestures this page has begun and ended, and the ids of its calls the engine refused. */
function watchGestures(page: Page) {
  const seen = { begun: 0, ended: 0, refusedEnds: 0 };
  const ends = new Set<unknown>();
  page.on("websocket", (socket) => {
    socket.on("framesent", ({ payload }) => {
      if (typeof payload !== "string") return;
      const { id, params } = JSON.parse(payload) as { id: unknown; params?: { gesture?: { phase: string } } };
      if (params?.gesture?.phase === "begin") seen.begun += 1;
      if (params?.gesture?.phase !== "end") return;
      seen.ended += 1;
      ends.add(id);
    });
    socket.on("framereceived", ({ payload }) => {
      if (typeof payload !== "string") return;
      const { id, error } = JSON.parse(payload) as { id?: unknown; error?: unknown };
      if (error !== undefined && ends.has(id)) seen.refusedEnds += 1;
    });
  });
  return seen;
}

for (const name of ["fader", "size"] as const) {
  const what = name === "fader" ? "a mixer fader" : "a device parameter";

  test(`T-161 finding 1: ${what} shows the engine's value again after the connection was lost in a drag`, async ({
    page,
    agent,
  }) => {
    const link = await controllableConnection(page);
    const control = (await openControls(page, agent))[name];
    // Released while offline, and released after the reconnect.
    for (const releasedOffline of [true, false]) {
      const { x, y } = await startDrag(page, control);
      link.setOffline(true);
      await expect(connection(page)).not.toHaveText("Connected");
      await page.mouse.move(x - 20, y, { steps: 3 });
      if (releasedOffline) await page.mouse.up();
      link.setOffline(false);
      await expect(connection(page)).toHaveText("Connected", { timeout: 15_000 });
      await expectInStep(control);
      const kept = await control.read();
      if (!releasedOffline) {
        await page.mouse.move(x - 40, y, { steps: 3 }); // the drag is over
        await page.mouse.up();
        await expectInStep(control);
        expect(await control.read()).toBeCloseTo(kept, 6);
      }
      await control.set(control.other);
      await expect.poll(() => shown(control.slider)).toBeCloseTo(control.other, 4);
    }
    // The next drag starts from the engine's value and works.
    await startDrag(page, control);
    await page.mouse.up();
    expect(await control.read()).toBeLessThan(control.other);
    await expectInStep(control);
  });

  test(`T-161 finding 2: a value typed into ${what} while disconnected is refused and stays in the field`, async ({
    page,
    agent,
  }) => {
    const link = await controllableConnection(page);
    const control = (await openControls(page, agent))[name];
    const before = await control.read();
    const input = field(page, control.label);
    await control.slider.locator(".value-number").click();
    await expect(input).toBeFocused();
    link.setOffline(true);
    await expect(connection(page)).not.toHaveText("Connected");
    await page.keyboard.type(control.typed);
    await page.keyboard.press("Enter");
    await expect(page.locator(".number-field-refusal")).toHaveText(
      "Not connected to the engine, so the value was not set.",
    );
    await expect(input).toBeFocused();
    await expect(input).toHaveValue(control.typed);

    // Once connected again, Enter applies the kept text.
    link.setOffline(false);
    await expect(connection(page)).toHaveText("Connected", { timeout: 15_000 });
    expect(await control.read()).toBe(before);
    await page.keyboard.press("Enter");
    await expect(input).toHaveCount(0);
    await expect.poll(control.read).not.toBe(before);
    await expectInStep(control);

    // Left while offline: the field closes and the status bar says why.
    const applied = await control.read();
    await control.slider.locator(".value-number").click();
    await page.keyboard.type("1");
    link.setOffline(true);
    await expect(connection(page)).not.toHaveText("Connected");
    await input.blur();
    await expect(input).toHaveCount(0);
    await expect(page.locator(".statusbar-error")).toContainText("Not connected to the engine");
    expect(await control.read()).toBe(applied);
  });

  test(`T-161 finding 4: a drag of ${what} ends exactly once, also when its release never arrives`, async ({
    page,
    agent,
  }) => {
    const seen = watchGestures(page);
    const control = (await openControls(page, agent))[name];
    // The listed events never reach the page.
    await page.evaluate(() => {
      const lost = new Set<string>();
      Object.assign(window, {
        loseEvents: (types: string[]) => (lost.clear(), types.forEach((t) => lost.add(t))),
      });
      for (const type of ["pointerup", "lostpointercapture"]) {
        window.addEventListener(type, (event) => lost.has(type) && event.stopImmediatePropagation(), true);
      }
    });
    const start = await control.read();
    const undoBefore = await undoStep(agent);
    let gestures = 0;
    // A normal release; only the lost capture tells of it; nothing does until the next move, or the next press.
    for (const [lost, next] of [
      [[], "move"],
      [["pointerup"], "move"],
      [["pointerup", "lostpointercapture"], "move"],
      [["pointerup", "lostpointercapture"], "press"],
    ] as const) {
      await page.evaluate(
        (types) => (window as unknown as { loseEvents(types: readonly string[]): void }).loseEvents(types),
        lost,
      );
      const { x, y } = await startDrag(page, control);
      // The cancel of another pointer (a second finger) does not end the drag.
      await control.slider.dispatchEvent("pointercancel", { pointerId: 99, bubbles: true });
      const dragged = await shown(control.slider);
      expect(dragged).toBeLessThan(start);
      await page.mouse.up();
      if (next === "move") {
        await page.mouse.move(x - 15, y, { steps: 3 });
      } else {
        await page.mouse.down();
        await page.evaluate(() =>
          (window as unknown as { loseEvents(types: string[]): void }).loseEvents([]),
        );
        await page.mouse.up();
        // A press without a move is a click on the number: it opens the field.
        await expect(field(page, control.label)).toBeFocused();
        await page.keyboard.press("Escape");
      }
      gestures += 1;
      await expect.poll(() => seen.ended).toBe(gestures);
      expect(seen.begun).toBe(gestures);
      await expect.poll(control.read).toBeCloseTo(dragged, 4);
      await expect.poll(() => undoStep(agent)).not.toBe(undoBefore);
      await agent.call("edit.undo", {}); // one step
      expect(await control.read()).toBeCloseTo(start, 6);
      expect(await undoStep(agent)).toBe(undoBefore);
      await expectInStep(control);
    }
    expect(seen).toMatchObject({ begun: gestures, ended: gestures });
  });

  test(`T-161 finding 6: no error when ${what} is deleted during its drag`, async ({ page, agent }) => {
    const seen = watchGestures(page);
    const { trackId, deviceId, ...controls } = await openControls(page, agent);
    const control = controls[name];
    await startDrag(page, control);
    if (name === "fader") await agent.call("track.delete", { trackId });
    else await agent.call("device.remove", { deviceId });
    await expect(control.slider).toHaveCount(0);
    await expect.poll(() => seen.refusedEnds).toBe(1); // the engine's answer has arrived
    await page.mouse.up();
    await page.waitForTimeout(200); // time for a message to be rendered
    await expect(page.locator(".statusbar-error")).toHaveCount(0);
  });
}

test("T-161 finding 1: a device parameter shows the engine's value again after the connection was lost in a wheel gesture", async ({
  page,
  agent,
}) => {
  // Faders and knobs of the mixer have no wheel gesture.
  const link = await controllableConnection(page);
  const { size } = await openControls(page, agent);
  await wheelUp(page, size.slider, 5);
  link.setOffline(true); // before the wheel has rested for 300 ms
  await expect(connection(page)).not.toHaveText("Connected");
  await page.waitForTimeout(400);
  link.setOffline(false);
  await expect(connection(page)).toHaveText("Connected", { timeout: 15_000 });
  await expectInStep(size);
  await size.set(size.other);
  await expect.poll(() => shown(size.slider)).toBeCloseTo(size.other, 4);
  await wheelUp(page, size.slider, 1);
  await expect.poll(size.read).toBeCloseTo(size.other + 0.01, 4);
});

test("T-161 finding 3: a key, press or reset during a wheel gesture ends the gesture first", async ({
  page,
  agent,
}) => {
  const seen = watchGestures(page);
  const { size } = await openControls(page, agent);
  const { slider } = size;
  const initial = await size.read(); // also the default
  const start = initial + 0.1;
  await size.set(start);
  await expect.poll(() => shown(slider)).toBeCloseTo(start, 4);
  const wheeled = start + 0.02;
  let gestures = 0;
  /** Two notches, then at once `act`; it is an undo step of its own after the wheel's. */
  const check = async (act: () => Promise<void>, expected: number): Promise<void> => {
    await wheelUp(page, slider, 2);
    await expect.poll(() => shown(slider)).toBeCloseTo(wheeled, 4);
    expect(seen.ended).toBe(gestures); // the wheel gesture is still open
    await act();
    gestures = seen.begun;
    await page.waitForTimeout(400); // longer than the wheel's rest: nothing may follow
    expect(seen.ended).toBe(seen.begun);
    expect(await size.read()).toBeCloseTo(expected, 4);
    await agent.call("edit.undo", {});
    expect(await size.read()).toBeCloseTo(wheeled, 4);
    await agent.call("edit.undo", {});
    expect(await size.read()).toBeCloseTo(start, 4);
    await expectInStep(size);
  };
  await check(() => page.keyboard.press("Delete"), initial);
  await check(() => page.keyboard.press("ArrowUp"), wheeled + 0.01);
  await check(() => slider.locator(".value-number").dblclick(), initial);
  await check(async () => {
    const { x, y } = await centre(slider);
    const width = (await slider.boundingBox())?.width ?? Number.NaN;
    await page.mouse.down();
    await page.mouse.move(x + width / 10, y, { steps: 3 });
    await page.mouse.up();
  }, wheeled + 0.1);
  await check(async () => {
    await page.keyboard.press("Enter");
    await expect(field(page, size.label)).toBeFocused();
    await page.keyboard.type("10");
    await page.keyboard.press("Enter");
    await expect(field(page, size.label)).toHaveCount(0);
  }, 0.1);
});

for (const [pluginId, pointName, parameterId, other] of [
  ["eq", "Mid 1", "mid1Freq", 3000],
  ["filter", "Point", "cutoff", 3000],
  ["compressor", "Threshold point", "threshold", -7],
  ["delay", "Time point", "time", 900],
  ["reverb", "Size point", "size", 100],
  ["chorus", "Point", "rate", 0.2],
] as const) {
  test(`T-165 a point of the ${pluginId} that disappears during a drag ends it, and the panel follows the engine again`, async ({
    page,
    agent,
  }) => {
    const { track } = await agent.call("track.create", { kind: "audio", name: "Bus" });
    const { device } = await agent.call("device.addEffect", { trackId: track.id, pluginId });
    const target = { deviceId: device.id, parameterId };
    const read = async () => (await agent.call("device.getParameter", target)).parameter;
    await openUi(page);
    await page.getByTestId(`track-header-${track.id}`).click();
    const panel = page.getByTestId(`device-${device.id}`);
    const point = panel.getByRole("slider", { name: `${device.name} ${pointName}`, exact: true });
    const number = page.getByTestId(`parameter-${device.id}-${parameterId}`);
    const axis = panel.locator(".graph-grid").first();
    await expect(point).toBeVisible();
    const before = await mark(agent, track.id);
    const { value: start } = await read();

    const { x, y } = await centre(point);
    await page.mouse.move(x, y);
    await page.mouse.down();
    await page.mouse.move(x + 25, y, { steps: 5 });
    await expect.poll(async () => (await read()).value).not.toBe(start);
    // A graph without a size has no points; the panel and its controls stay.
    const plot = panel.locator(".graph-plot").first();
    await plot.evaluate((element) => void (element.style.display = "none"));
    await expect(point).toHaveCount(0);
    await expectOneStep(agent, before);
    await page.mouse.up();
    await plot.evaluate((element) => void (element.style.display = ""));
    const dragged = await read();
    await expect(point).toHaveAttribute("aria-valuenow", String(dragged.value));
    const draggedAxis = await axis.innerHTML();

    await agent.call("device.setParameter", { ...target, value: other });
    const { text, normalized } = await read();
    await expect(point).toHaveAttribute("aria-valuenow", String(other));
    await expect(number).toHaveAttribute("aria-valuetext", text);
    await expect(number).toHaveAttribute("aria-valuenow", String(normalized));
    // The time axis is no longer held for the drag.
    if (pluginId === "reverb") expect(await axis.innerHTML()).not.toBe(draggedAxis);
    await expect(page.locator(".statusbar-error")).toHaveCount(0);
  });
}

/** Holds back what the engine sends to this page from its next answer to device.setParameter on, as a busy engine or
    page would. The order stays: the engine answers before it reports the change. */
async function holdAnswers(page: Page): Promise<{ hold: () => void; held: () => number; letGo: () => void }> {
  let holding = false;
  const waiting: (() => void)[] = [];
  await page.routeWebSocket(engineUrl(), (ws) => {
    const server = ws.connectToServer();
    const ids = new Set<unknown>();
    ws.onMessage((data) => {
      const { id, method } = JSON.parse(String(data)) as { id: unknown; method: string };
      if (method === "device.setParameter") ids.add(id);
      server.send(data);
    });
    server.onMessage((data) => {
      const { id } = JSON.parse(String(data)) as { id?: unknown };
      if (holding && (waiting.length > 0 || ids.has(id))) waiting.push(() => ws.send(data));
      else ws.send(data);
    });
  });
  return {
    hold: () => void (holding = true),
    held: () => waiting.length,
    letGo: () => {
      holding = false;
      for (const send of waiting.splice(0)) send();
    },
  };
}

test("T-165 keys on a number and on its point before the engine's answer count from the new value", async ({
  page,
  agent,
}) => {
  const answers = await holdAnswers(page);
  const { track } = await agent.call("track.create", { kind: "audio", name: "Bus" });
  const { device } = await agent.call("device.addEffect", { trackId: track.id, pluginId: "compressor" });
  const target = { deviceId: device.id, parameterId: "ratio" };
  const read = async () => (await agent.call("device.getParameter", target)).parameter;
  const value = async () => (await read()).value;
  await agent.call("device.setParameter", { ...target, value: 4 });
  await openUi(page);
  await page.getByTestId(`track-header-${track.id}`).click();
  const point = page.getByRole("slider", { name: "Compressor Ratio point", exact: true });
  const number = page.getByRole("slider", { name: "Compressor Ratio", exact: true });
  await expect(point).toHaveAttribute("aria-valuenow", "4");

  // A plain value from the point: the number does not know its position yet.
  await point.focus();
  await page.keyboard.press("ArrowUp");
  await expect.poll(value).toBe(4.36);
  await expect(number).toHaveAttribute("aria-valuenow", String((await read()).normalized));
  answers.hold();
  await page.keyboard.press("ArrowDown");
  await expect.poll(value).toBe(4);
  await expect.poll(answers.held).toBeGreaterThan(0);
  await number.focus();
  await page.keyboard.press("ArrowUp");
  await page.keyboard.press("ArrowUp");
  answers.letGo();
  await expect.poll(async () => (await read()).normalized).toBeCloseTo(0.52, 5);
  await expect(number).toHaveAttribute("aria-valuenow", String((await read()).normalized));

  // A position from the number: the point does not know its plain value yet. The key is not lost, nor are the next ones.
  answers.hold();
  await page.keyboard.press("PageUp");
  await expect.poll(async () => (await read()).normalized).toBeCloseTo(0.62, 5);
  const raised = (await value()) ?? NaN;
  await point.focus();
  await page.keyboard.press("PageDown");
  await page.keyboard.press("ArrowUp");
  answers.letGo();
  await expect.poll(value).toBe(Math.round(Math.round(raised * 50) * 2 ** (1 / 8)) / 100);

  // Delete waits its turn.
  answers.hold();
  await page.keyboard.press("ArrowUp");
  await number.focus();
  await page.keyboard.press("ArrowUp");
  await page.keyboard.press("Delete");
  answers.letGo();
  const { defaultValue } = await read();
  await expect.poll(value).toBe(defaultValue);
  await expect(point).toHaveAttribute("aria-valuenow", String(defaultValue));
});

test("T-167 keys that wait on a number are dropped when it loses the focus: no field takes the focus back", async ({
  page,
  agent,
}) => {
  const answers = await holdAnswers(page);
  const { track } = await agent.call("track.create", { kind: "audio", name: "Bus" });
  const { device } = await agent.call("device.addEffect", { trackId: track.id, pluginId: "compressor" });
  const target = { deviceId: device.id, parameterId: "ratio" };
  const value = async () => (await agent.call("device.getParameter", target)).parameter.value;
  await agent.call("device.setParameter", { ...target, value: 4 });
  await openUi(page);
  await page.getByTestId(`track-header-${track.id}`).click();
  const point = page.getByRole("slider", { name: "Compressor Ratio point", exact: true });
  const number = page.getByRole("slider", { name: "Compressor Ratio", exact: true });
  await expect(point).toHaveAttribute("aria-valuenow", "4");
  await point.focus();
  answers.hold();
  await page.keyboard.press("ArrowUp");
  await expect.poll(value).toBe(4.36);
  await expect.poll(answers.held).toBeGreaterThan(0);
  await number.focus();
  await page.keyboard.press("Enter");
  await page.keyboard.press("ArrowUp");
  await page.keyboard.press("Tab");
  await expect(number).not.toBeFocused();
  const focused = await page.evaluateHandle(() => document.activeElement);
  answers.letGo();
  await expect(number).toHaveAttribute("aria-valuetext", /^4\.36/);
  await page.waitForTimeout(200); // time to do the wrong thing
  expect(await page.evaluate((element) => document.activeElement === element, focused)).toBe(true);
  await expect(page.locator(".number-field")).toHaveCount(0);
  expect(await value()).toBe(4.36);
});

for (const kind of ["separate presses", "a held key"] as const) {
  test(`T-165 ${kind} during a slow answer: the UI stays, and no long tail of keys runs afterwards`, async ({
    page,
    agent,
  }) => {
    const errors: string[] = [];
    page.on("pageerror", ({ message }) => errors.push(message));
    const answers = await holdAnswers(page);
    const { track } = await agent.call("track.create", { kind: "audio", name: "Bus" });
    const { device } = await agent.call("device.addEffect", { trackId: track.id, pluginId: "compressor" });
    const target = { deviceId: device.id, parameterId: "ratio" };
    const read = async () => (await agent.call("device.getParameter", target)).parameter;
    const value = async () => (await read()).value;
    await agent.call("device.setParameter", { ...target, value: 4.36 });
    await openUi(page);
    await page.getByTestId(`track-header-${track.id}`).click();
    const point = page.getByRole("slider", { name: "Compressor Ratio point", exact: true });
    const number = page.getByRole("slider", { name: "Compressor Ratio", exact: true });
    await expect(point).toHaveAttribute("aria-valuenow", "4.36");

    // A plain value from the point: the number does not know its position until the answer.
    await point.focus();
    answers.hold();
    await page.keyboard.press("ArrowDown");
    await expect.poll(value).toBe(4);
    await expect.poll(answers.held).toBeGreaterThan(0);
    const start = (await read()).normalized;
    await number.focus();
    for (let i = 0; i < 80; i += 1) {
      await page.keyboard.down("ArrowUp"); // a repeat if the key is down already
      if (kind === "separate presses") await page.keyboard.up("ArrowUp");
    }
    await page.keyboard.up("ArrowUp");
    answers.letGo();

    // The held key was pressed once. Of the separate presses the first few count.
    const steps = kind === "a held key" ? 1 : MAX_WAITING_KEYS;
    await expect.poll(async () => (await read()).normalized).toBeCloseTo(start + steps * 0.01, 5);
    await expect(number).toHaveAttribute("aria-valuenow", String((await read()).normalized));
    await page.waitForTimeout(300); // nothing more comes
    expect((await read()).normalized).toBeCloseTo(start + steps * 0.01, 5);
    // One undo step per key, and the control works as before.
    for (let i = 0; i < steps; i += 1) await agent.call("edit.undo", {});
    expect(await value()).toBe(4);
    await expect(point).toHaveAttribute("aria-valuenow", "4");
    await page.keyboard.press("ArrowUp");
    await expect.poll(async () => (await read()).normalized).toBeCloseTo(start + 0.01, 5);
    expect(errors).toEqual([]);
  });
}

test("T-165 a choice before the engine's answer to a point's key is not ignored", async ({ page, agent }) => {
  const answers = await holdAnswers(page);
  const { track } = await agent.call("track.create", { kind: "audio", name: "Bus" });
  const { device } = await agent.call("device.addEffect", { trackId: track.id, pluginId: "delay" });
  const target = { deviceId: device.id, parameterId: "noteValue" };
  const value = async () => (await agent.call("device.getParameter", target)).parameter.value;
  await agent.call("device.setParameter", { deviceId: device.id, parameterId: "sync", value: 1 });
  await agent.call("device.setParameter", { ...target, value: 17 }); // the last one, at position 1 exactly
  await openUi(page);
  await page.getByTestId(`track-header-${track.id}`).click();
  const start = await value();
  answers.hold();
  await page.getByRole("slider", { name: "Delay Note value point" }).focus();
  await page.keyboard.press("ArrowRight");
  await expect.poll(value).not.toBe(start);
  await page.getByRole("combobox", { name: "Delay Note value" }).selectOption({ index: 17 });
  answers.letGo();
  await expect.poll(value).toBe(start);
});

test("T-166 Ctrl+Z pressed while a key waits for the engine's answer undoes that key's step", async ({
  page,
  agent,
}) => {
  const answers = await holdAnswers(page);
  const { track } = await agent.call("track.create", { kind: "audio", name: "Bus" });
  const { device } = await agent.call("device.addEffect", { trackId: track.id, pluginId: "compressor" });
  const target = { deviceId: device.id, parameterId: "ratio" };
  const value = async () => (await agent.call("device.getParameter", target)).parameter.value;
  await agent.call("device.setParameter", { ...target, value: 4 });
  await openUi(page);
  await page.getByTestId(`track-header-${track.id}`).click();
  const point = page.getByRole("slider", { name: "Compressor Ratio point", exact: true });
  const number = page.getByRole("slider", { name: "Compressor Ratio", exact: true });
  await expect(point).toHaveAttribute("aria-valuenow", "4");

  for (const [first, second] of [
    [point, number], // the number's key waits, because only the engine knows the new position
    [number, point],
  ] as const) {
    answers.hold();
    await first.press("ArrowUp");
    await expect.poll(value).toBeGreaterThan(4.1);
    const stepOne = await value();
    await expect.poll(answers.held).toBeGreaterThan(0);
    await second.press("ArrowUp");
    await page.keyboard.press("Control+z");
    await page.waitForTimeout(200); // nothing may be sent meanwhile, which no event tells
    expect(await value()).toBe(stepOne);
    answers.letGo();
    // The second step is made and undone; the first one stays.
    await expect
      .poll(async () => (await agent.call("edit.getHistory", {})).redoDescription)
      .toBe("device.setParameter");
    expect(await value()).toBe(stepOne);
    await page.keyboard.press("Control+Shift+z");
    await expect.poll(value).toBeGreaterThan((stepOne ?? 0) + 0.1);
    for (let i = 0; i < 2; i += 1) await agent.call("edit.undo", {});
    await expect(point).toHaveAttribute("aria-valuenow", "4");
  }
  await expect(page.locator(".statusbar-error")).toHaveCount(0);
});
