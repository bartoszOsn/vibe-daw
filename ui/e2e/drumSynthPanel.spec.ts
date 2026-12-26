// T-169: the panel of the drum synth. AC1 a click on a pad plays and selects it, and its parameters change the drawn
// waveform, which is compared with a render of the engine; AC2 a kit changes all pads in one undo step. Also: the pads
// light up during playback, the decay point, every parameter within reach, narrow windows, the keyboard.
import { mkdirSync, mkdtempSync, readFileSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import type { Locator, Page } from "@playwright/test";
import type { EngineClient } from "../src/engine/rpcClient";
import { type DrumDefinition, DRUMS, parameterIdsOf } from "../src/panels/drumSynth/drums";
import { controllableConnection, engineUrl, expect, openUi, test } from "./fixtures";
import { expectOneStep, mark, newestStep, set, watchTraffic } from "./panelHelpers";

const reportDir = resolve(dirname(fileURLToPath(import.meta.url)), "../../docs/reports/T-169");

async function screenshot(page: Page, name: string): Promise<void> {
  mkdirSync(reportDir, { recursive: true });
  await page.screenshot({ path: resolve(reportDir, name) });
}

const drumOf = (id: string): DrumDefinition => {
  const drum = DRUMS.find((candidate) => candidate.id === id);
  if (drum === undefined) throw new Error(id);
  return drum;
};

/** A MIDI track with the drum synth, selected in the UI. */
async function openPanel(page: Page, agent: EngineClient) {
  const { track } = await agent.call("track.create", { kind: "midi", name: "Beat" });
  const { device: added } = await agent.call("device.addInstrument", {
    trackId: track.id,
    pluginId: "drumSynth",
  });
  const deviceId = added.id;
  await openUi(page);
  await page.getByTestId(`track-header-${track.id}`).click();
  const device = page.getByTestId(`device-${deviceId}`);
  const waveform = device.getByTestId(`drum-waveform-${deviceId}`);
  await expect(waveform).toBeAttached();
  const pad = (drum: DrumDefinition): Locator =>
    device.getByRole("button", { name: `Drum Synth ${drum.name} pad`, exact: true });
  const graph = (drum: DrumDefinition): Locator =>
    device.getByRole("group", { name: `Drum Synth ${drum.name} waveform`, exact: true });
  const parameters = async () =>
    Object.fromEntries(
      (await agent.call("device.listParameters", { deviceId })).parameters.map(({ id, value }) => [
        id,
        value ?? NaN,
      ]),
    );
  const value = async (id: string): Promise<number> => (await parameters())[id] ?? NaN;
  /** The drawing of a drum once it has settled. */
  const drawing = async (drum: DrumDefinition): Promise<string> => {
    await expect(graph(drum).getByTestId(`drum-waveform-${deviceId}`)).toBeAttached();
    return (await waveform.getAttribute("d")) ?? "";
  };
  const plot = async (drum: DrumDefinition) => {
    const box = await graph(drum).locator(".graph-plot").boundingBox();
    if (box === null) throw new Error("no graph");
    return box;
  };
  const point = (drum: DrumDefinition): Locator =>
    device.getByRole("slider", { name: `Drum Synth ${drum.name} decay point`, exact: true });
  const pointX = async (drum: DrumDefinition): Promise<number> => {
    const box = await point(drum).boundingBox();
    if (box === null) throw new Error("no point");
    return box.x + box.width / 2;
  };
  return {
    trackId: track.id,
    deviceId,
    device,
    waveform,
    pad,
    graph,
    parameters,
    value,
    drawing,
    plot,
    point,
    pointX,
  };
}

/** The hits the engine reports to an agent, and the level behind the drum synth. */
async function listen(agent: EngineClient, deviceId: string) {
  const heard = { hits: [] as { drum: string; velocity: number }[], peakDb: -160 };
  const off = agent.onNotification("live.data", (data) => {
    if (data.deviceId !== deviceId) return;
    heard.hits.push(...(data.drumHits ?? []));
    heard.peakDb = Math.max(heard.peakDb, data.output.peakDb);
  });
  await agent.call("live.watch", { deviceId });
  return { heard, off };
}

/** Records the brightest light of every pad, frame by frame, as it is on the screen. */
async function watchLights(page: Page): Promise<() => Promise<Record<string, number>>> {
  await page.evaluate(() => {
    const brightest = new Map<string, number>();
    (window as unknown as { padLights: Map<string, number> }).padLights = brightest;
    const look = (): void => {
      for (const pad of Array.from(document.querySelectorAll<HTMLElement>(".drum-pad"))) {
        const light = pad.querySelector(".drum-pad-light");
        const name = pad.dataset["testid"]?.split("-").pop() ?? "";
        const opacity = light === null ? 0 : Number(getComputedStyle(light).opacity);
        if (opacity > 0) brightest.set(name, Math.max(brightest.get(name) ?? 0, opacity));
      }
      requestAnimationFrame(look);
    };
    look();
  });
  return () =>
    page.evaluate(() => {
      const { padLights } = window as unknown as { padLights: Map<string, number> };
      const seen = Object.fromEntries(padLights);
      padLights.clear();
      return seen;
    });
}

test("T-169 AC1 clicking a pad plays and selects its drum", async ({ page, agent }) => {
  const panel = await openPanel(page, agent);
  const { deviceId, device, pad } = panel;
  const { heard, off } = await listen(agent, deviceId);
  const lights = await watchLights(page);
  const before = await newestStep(agent);
  await expect(pad(drumOf("kick"))).toHaveAttribute("aria-pressed", "true");
  for (const drum of [...DRUMS].reverse()) {
    // The drum before it has faded, so that the level is this one's.
    await expect
      .poll(async () => (await agent.call("live.getData", { deviceId })).output.peakDb, { timeout: 15_000 })
      .toBeLessThan(-90);
    heard.hits.length = 0;
    heard.peakDb = -160;
    await lights();
    await pad(drum).click();
    await expect(pad(drum)).toHaveAttribute("aria-pressed", "true");
    await expect(device.locator('.drum-pad[aria-pressed="true"]')).toHaveCount(1);
    await expect(device.getByRole("group", { name: `Drum Synth ${drum.name}`, exact: true })).toBeVisible();
    await expect.poll(() => heard.hits, drum.name).toEqual([{ drum: drum.id, velocity: 100 }]);
    await expect.poll(() => heard.peakDb, drum.name).toBeGreaterThan(-40);
    // Its pad lights up, no other.
    const lit: Record<string, number> = {};
    await expect
      .poll(async () => Object.keys(Object.assign(lit, await lights())), drum.name)
      .toEqual([drum.id]);
    expect(lit[drum.id]).toBeGreaterThan(0.7);
    await panel.drawing(drum);
  }
  expect(await newestStep(agent)).toBe(before); // playing and selecting change nothing in the project

  // From the keyboard: Enter plays the focused pad.
  heard.hits.length = 0;
  await pad(drumOf("snare")).focus();
  await page.keyboard.press("Enter");
  await expect(pad(drumOf("snare"))).toHaveAttribute("aria-pressed", "true");
  await expect.poll(() => heard.hits).toEqual([{ drum: "snare", velocity: 100 }]);
  off();
});

test("T-169 AC1 every parameter of every drum but the pan changes the drawn waveform, one undo step each", async ({
  page,
  agent,
}) => {
  test.setTimeout(180_000);
  const panel = await openPanel(page, agent);
  const { trackId, deviceId, device, pad, waveform, drawing } = panel;
  let changed = 0;
  for (const drum of DRUMS) {
    await pad(drum).click();
    const first = await drawing(drum);
    for (const id of parameterIdsOf(drum)) {
      const before = await mark(agent, trackId);
      const control = device.getByTestId(`parameter-${deviceId}-${id}`);
      const from = await panel.value(id);
      await control.focus();
      await page.keyboard.press("PageUp");
      await expect.poll(() => panel.value(id), id).not.toBe(from);
      if (id.endsWith("Pan")) {
        // Not in the picture. A later change shows that there was time to draw it.
        await page.waitForTimeout(300);
        await expect(waveform).toHaveAttribute("d", first);
      } else {
        await expect(waveform, id).not.toHaveAttribute("d", first);
        changed += 1;
      }
      await expectOneStep(agent, before, true);
      await expect(waveform, id).toHaveAttribute("d", first);
    }
  }
  expect(changed).toBe(42);

  // Live during a drag.
  await pad(drumOf("kick")).click();
  await drawing(drumOf("kick"));
  await screenshot(page, "kick.png");
  const first = (await waveform.getAttribute("d")) ?? "";
  const before = await mark(agent, trackId);
  const pitchDecay = await device.getByTestId(`parameter-${deviceId}-kickPitchDecay`).boundingBox();
  if (pitchDecay === null) throw new Error("no number");
  await page.mouse.move(pitchDecay.x + pitchDecay.width / 2, pitchDecay.y + pitchDecay.height / 2);
  await page.mouse.down();
  await page.mouse.move(pitchDecay.x + pitchDecay.width / 2 + 25, pitchDecay.y + pitchDecay.height / 2, {
    steps: 5,
  });
  await expect(waveform).not.toHaveAttribute("d", first);
  expect(await newestStep(agent)).toBe(before);
  await screenshot(page, "kick-parameter-dragged.png");
  await page.mouse.up();
  await expectOneStep(agent, before, true);
  await expect(waveform).toHaveAttribute("d", first);
});

/** The left channel of a stereo float WAV. */
function leftChannel(path: string): number[] {
  const file = readFileSync(path);
  const data = file.indexOf("data", 12, "latin1");
  const frames = file.readUInt32LE(data + 4) / 8;
  return Array.from({ length: frames }, (_, frame) => file.readFloatLE(data + 8 + frame * 8));
}

test("T-169 AC1 the drawn waveform is what the engine renders for a hit of the drum", async ({
  page,
  agent,
}, testInfo) => {
  test.setTimeout(90_000);
  const panel = await openPanel(page, agent);
  const { trackId, deviceId, pad, waveform } = panel;
  const { clip } = await agent.call("clip.createMidi", { trackId, start: 0, length: 16 });
  const rate = 48000;
  const loudness: Record<string, number> = { kickVolume: 5, snareVolume: -6 };
  const { presets } = await agent.call("device.listPresets", { deviceId });
  for (const kit of ["Init", "Hard Industrial"]) {
    const presetId = presets.find(({ name }) => name === kit)?.id ?? "";
    await agent.call("device.loadPreset", { deviceId, presetId });
    await set(agent, deviceId, loudness);
    for (const drum of DRUMS) {
      const what = `${kit}, ${drum.name}`;
      const { noteIds } = await agent.call("notes.add", {
        clipId: clip.id,
        notes: [{ pitch: drum.note, start: 1, length: 1, velocity: 127 }],
      });
      const path = testInfo.outputPath(`${kit}-${drum.id}.wav`);
      await agent.call("project.render", { path, start: 1, end: 15, sampleRate: rate });
      await agent.call("notes.remove", { clipId: clip.id, noteIds });
      const rendered = leftChannel(path);

      await pad(drum).click();
      const { lengthMs, note } = await agent.call("drumSynth.getWaveform", { deviceId, drum: drum.id });
      expect(note).toBe(drum.note);
      const parts = 600;
      const length = (lengthMs / 1000) * rate;
      const highest = (values: number[]): number => values.reduce((a, b) => Math.max(a, b), -Infinity);
      const expected = Array.from({ length: parts }, (_, part) => {
        const from = Math.floor((part * length) / parts);
        const samples = rendered.slice(from, Math.max(from + 1, Math.floor(((part + 1) * length) / parts)));
        return [highest(samples), -highest(samples.map((sample) => -sample))] as const;
      });
      const peak = highest(expected.map(([high, low]) => Math.max(high, -low)));
      expect(peak, what).toBeGreaterThan(0.02);
      // Read from the screen, with the numbers next to the grid lines as the scale.
      const labels = panel.graph(drum).locator(".graph-line-y span");
      const drawn = async () => {
        const top = 10 ** (Number((await labels.first().textContent())?.replace("\u2212", "-")) / 20);
        const { d, width, height } = await waveform.evaluate((element) => ({
          d: element.getAttribute("d") ?? "",
          width: element.closest("svg")?.clientWidth ?? 0,
          height: element.closest("svg")?.clientHeight ?? 0,
        }));
        const points = [...d.matchAll(/([\d.-]+) ([\d.-]+)/g)].map(([, x, y]) => ({
          x: Number(x) / width,
          sample: top * (1 - (2 * Number(y)) / height),
        }));
        return points;
      };
      await expect
        .poll(async () => {
          const points = await drawn();
          if (points.length !== 2 * parts) return Infinity;
          return Math.max(
            ...expected.map(([high, low], part) =>
              Math.max(
                Math.abs((points[part]?.sample ?? NaN) - high),
                Math.abs((points[2 * parts - 1 - part]?.sample ?? NaN) - low),
              ),
            ),
          );
        }, what)
        .toBeLessThan(0.004 * Math.max(0.5, peak)); // the labels are rounded to whole dB
      // Along the time axis: the point stands where the hit ends (except for the snare's longer tone).
      const points = await drawn();
      const { x, width } = await panel.plot(drum);
      const end = (points[parts - 1]?.x ?? NaN) * (parts / (parts - 0.5)) * width;
      const snareTone =
        drum.id === "snare" && (await panel.value("snareToneDecay")) > (await panel.value("snareDecay"));
      if (!snareTone) expect(Math.abs((await panel.pointX(drum)) - x - end), what).toBeLessThan(1);
    }
  }
});

test("T-169 AC2 loading a kit changes all pads in one undo step", async ({ page, agent }) => {
  test.setTimeout(90_000);
  const panel = await openPanel(page, agent);
  const { trackId, device, pad, drawing, parameters, waveform } = panel;
  const drawings = async (): Promise<Record<string, string>> => {
    const result: Record<string, string> = {};
    for (const drum of DRUMS) {
      await pad(drum).click();
      result[drum.id] = await drawing(drum);
    }
    return result;
  };
  await set(agent, panel.deviceId, { kickPan: -40, cymbalVolume: -12 }); // own settings: a kit replaces them
  const start = await parameters();
  const first = await drawings();
  const before = await mark(agent, trackId);

  const kits = device.getByRole("combobox", { name: "Drum Synth preset" });
  await expect(kits.locator("option").first()).toHaveText("Load kit\u2026");
  // It says that the kits are quieter than the default sound.
  await expect(kits.locator("> option")).toHaveText(["Load kit\u2026", "Init"]);
  await expect(kits.locator("optgroup")).toHaveAttribute("label", /2\.5 dB quieter than Init/);
  await expect(kits.locator("optgroup option")).toHaveCount(6);
  await kits.selectOption({ label: "Analog Boom" });
  // The shown drum at once, and every other one.
  await expect(waveform).not.toHaveAttribute("d", first["cymbal"] ?? "");
  const kit = await parameters();
  const second = await drawings();
  for (const drum of DRUMS) {
    expect(second[drum.id], drum.name).not.toBe(first[drum.id]);
    const ids = parameterIdsOf(drum);
    expect(ids.filter((id) => kit[id] !== start[id]).length, drum.name).toBeGreaterThan(1);
  }
  await screenshot(page, "kit.png");

  expect(await newestStep(agent)).toBe("device.loadPreset");
  await agent.call("edit.undo", {});
  expect(await newestStep(agent)).toBe(before);
  await expect(waveform).toHaveAttribute("d", first["cymbal"] ?? "");
  expect(await parameters()).toEqual(start);
  expect(await drawings()).toEqual(first);
  await agent.call("edit.redo", {});
  await expect(waveform).toHaveAttribute("d", second["cymbal"] ?? "");
  expect(await parameters()).toEqual(kit);
});

/** Opens the number field of a drum's decay and types into it. */
async function typeDecay(page: Page, { device }: { device: Locator }, drum: DrumDefinition, text: string) {
  const name = `Drum Synth ${drum.name} Decay`;
  await device.getByRole("slider", { name, exact: true }).locator(".value-number").click();
  const field = page.getByRole("textbox", { name: `${name} value`, exact: true });
  await expect(field).toBeFocused();
  await page.keyboard.type(text);
  return field;
}

test("T-169 finding 1: a typed value is applied, or refused with a message, when another pad is pressed", async ({
  page,
  agent,
}) => {
  const panel = await openPanel(page, agent);
  const { trackId, pad, value } = panel;
  const [kick, snare] = [drumOf("kick"), drumOf("snare")];
  const status = page.locator(".statusbar-error");
  const start = await value("kickDecay");

  const before = await mark(agent, trackId);
  let field = await typeDecay(page, panel, kick, "2000");
  await pad(snare).click();
  await expect(pad(snare)).toHaveAttribute("aria-pressed", "true");
  await expect(field).toHaveCount(0);
  await expect.poll(() => value("kickDecay")).toBe(2000);
  await expectOneStep(agent, before, true);
  expect(await value("kickDecay")).toBe(start);

  const snareDecay = await value("snareDecay");
  field = await typeDecay(page, panel, snare, "loud");
  await pad(kick).click();
  await expect(pad(kick)).toHaveAttribute("aria-pressed", "true");
  await expect(field).toHaveCount(0);
  await expect(status).toContainText("Snare Decay cannot be set to \u201cloud\u201d. Type a number from");
  expect(await value("snareDecay")).toBe(snareDecay);
  expect(await value("kickDecay")).toBe(start);

  // Nothing typed, or cancelled: nothing is sent.
  const unchanged = await mark(agent, trackId);
  await typeDecay(page, panel, kick, "");
  await pad(snare).click();
  await typeDecay(page, panel, snare, "900");
  await page.keyboard.press("Escape");
  await pad(kick).click();
  await expect(pad(kick)).toHaveAttribute("aria-pressed", "true");
  await page.waitForTimeout(300);
  expect(await newestStep(agent)).toBe(unchanged);
});

test("T-169 finding 1: a typed value is applied in every way the field can disappear", async ({
  page,
  agent,
}) => {
  const panel = await openPanel(page, agent);
  const { trackId, deviceId, device, pad, value } = panel;
  const { track: other } = await agent.call("track.create", { kind: "midi", name: "Other" });
  const kick = drumOf("kick");
  const fold = device.getByRole("button", { name: "Show Drum Synth panel" });
  const ways: [string, () => Promise<void>, () => Promise<void>][] = [
    [
      "keyboard",
      async () => {
        // Tab goes on to the next number, Shift+Tab back to the pads.
        for (
          let i = 0;
          i < 20 && !(await pad(drumOf("cymbal")).evaluate((e) => e.matches(":focus")));
          i += 1
        ) {
          await page.keyboard.press("Shift+Tab");
        }
        await page.keyboard.press("Enter");
        await expect(pad(drumOf("cymbal"))).toHaveAttribute("aria-pressed", "true");
      },
      () => pad(kick).click(),
    ],
    [
      "a pad pressed by a screen reader, which moves no focus",
      () => pad(drumOf("clap")).evaluate((element: HTMLElement) => element.click()),
      () => pad(kick).click(),
    ],
    ["folding", () => fold.click(), () => fold.click()],
    [
      "folding by a screen reader",
      () => fold.evaluate((element: HTMLElement) => element.click()),
      () => fold.click(),
    ],
    [
      "folding by a double-click on the title",
      () => device.locator(".device-name").dblclick(),
      () => fold.click(),
    ],
    [
      "another track",
      () => page.getByTestId(`track-header-${other.id}`).click(),
      () => page.getByTestId(`track-header-${trackId}`).click(),
    ],
    [
      "closing the devices",
      () => page.getByRole("button", { name: "Close devices" }).click(),
      () => page.getByTestId(`track-header-${trackId}`).click(),
    ],
  ];
  let decay = 1000;
  for (const [way, leave, comeBack] of ways) {
    decay += 100;
    const before = await mark(agent, trackId);
    const field = await typeDecay(page, panel, kick, String(decay));
    await leave();
    await expect(field, way).toHaveCount(0);
    await expect.poll(() => value("kickDecay"), way).toBe(decay);
    await expectOneStep(agent, before);
    await comeBack();
    await expect(pad(kick), way).toBeVisible();
    await pad(kick).click();
  }

  // The device disappears under the user's hands: there is nothing left to set, and the status bar says so.
  const field = await typeDecay(page, panel, kick, "700");
  await agent.call("device.remove", { deviceId });
  await expect(field).toHaveCount(0);
  await expect(page.locator(".statusbar-error")).toContainText("Could not set Kick Decay");
});

test.describe("T-169 finding 3: a typed value and another project", () => {
  let folder = "";
  test.beforeEach(() => {
    folder = mkdtempSync(join(tmpdir(), "vibe-e2e-t169-"));
  });
  test.afterEach(() => rmSync(folder, { recursive: true, force: true }));

  const statusOf = (page: Page) => page.locator(".statusbar-error");
  const NOT_SET = "Another project or version was opened, so Drum Synth Kick Decay was not set.";

  /** Two saved songs whose drum synths have the same id, the first one open in the UI. */
  async function twoSongs(page: Page, agent: EngineClient) {
    const song = async (name: string, decay: number) => {
      await agent.call("project.new", {});
      const { track } = await agent.call("track.create", { kind: "midi", name });
      const { device } = await agent.call("device.addInstrument", {
        trackId: track.id,
        pluginId: "drumSynth",
      });
      await set(agent, device.id, { kickDecay: decay });
      const path = join(folder, `${name}.vibe`);
      await agent.call("project.save", { path });
      return { path, trackId: track.id, deviceId: device.id, decay };
    };
    const b = await song("Song B", 550);
    const a = await song("Song A", 800);
    expect(a.deviceId).toBe(b.deviceId);
    expect(a.trackId).toBe(b.trackId);
    await openUi(page);
    const header = page.getByTestId(`track-header-${a.trackId}`);
    const device = page.getByTestId(`device-${a.deviceId}`);
    const decay = async () =>
      (await agent.call("device.getParameter", { deviceId: a.deviceId, parameterId: "kickDecay" })).parameter
        .value;
    /** Nothing was written into the open project, also not a moment later. */
    const expectUntouched = async (expected: number, what: string) => {
      await page.waitForTimeout(300);
      expect(await decay(), what).toBe(expected);
      expect((await agent.call("edit.getHistory", {})).canUndo, what).toBe(false);
      expect((await agent.call("project.get", {})).dirty, what).toBe(false);
    };
    return { a, b, header, device, decay, expectUntouched };
  }

  test("T-169 finding 3: is not written into a project that another client opens", async ({
    page,
    agent,
  }) => {
    const { a, b, header, device, decay, expectUntouched } = await twoSongs(page, agent);
    const status = statusOf(page);
    for (const [what, next] of [
      ["another project", b],
      ["the same project again", a],
    ] as const) {
      await agent.call("project.open", { path: a.path });
      await header.click();
      const field = await typeDecay(page, { device }, drumOf("kick"), "1234");
      await agent.call("project.open", { path: next.path });
      await expect(field, what).toHaveCount(0);
      await expect(status, what).toHaveText(NOT_SET);
      await expectUntouched(next.decay, what);

      // Typing works again.
      await header.click();
      await typeDecay(page, { device }, drumOf("kick"), "1000");
      await page.keyboard.press("Enter");
      await expect.poll(decay, what).toBe(1000);
    }
  });

  test("T-169 finding 3: nor by a field that stays open, for a fader or another version", async ({
    page,
    agent,
  }) => {
    const { a, b, header, device, expectUntouched } = await twoSongs(page, agent);
    const status = statusOf(page);
    const volume = page.getByRole("textbox", { name: "Song A volume value", exact: true });
    // The track's header stays, because the track of the other project has the same id.
    await page.getByRole("slider", { name: "Song A volume", exact: true }).locator(".value-number").click();
    await expect(volume).toBeFocused();
    await page.keyboard.type("-12");
    await agent.call("project.open", { path: b.path });
    const other = page.getByRole("textbox", { name: "Song B volume value", exact: true });
    await expect(other).toHaveValue("-12");
    await page.keyboard.press("Enter");
    await expect(other).toHaveCount(0);
    await expect(status).toHaveText(/^Another project or version was opened, so .* volume was not set\.$/);
    await expectUntouched(b.decay, "fader");
    expect((await agent.call("project.get", {})).tracks[0]?.volumeDb).toBe(0);

    // The panel stays open when an agent toggles A/B.
    await agent.call("project.open", { path: a.path });
    await agent.call("version.save", { name: "A" });
    await set(agent, a.deviceId, { kickDecay: 900 });
    await agent.call("version.save", { name: "B" });
    await agent.call("version.setAB", { a: "v1", b: "v2" });
    await header.click();
    const field = await typeDecay(page, { device }, drumOf("kick"), "1234");
    await agent.call("version.toggleAB", {});
    await expect(page.getByRole("button", { name: /^A\/B: A active/ })).toBeVisible();
    await field.blur();
    await expect(field).toHaveCount(0);
    await expect(status).toHaveText(NOT_SET);
    await page.waitForTimeout(300);
    const { parameter } = await agent.call("device.getParameter", {
      deviceId: a.deviceId,
      parameterId: "kickDecay",
    });
    expect(parameter.value).toBe(a.decay);
  });

  test("T-169 finding 3: nor when the project was opened while the connection was lost", async ({
    page,
    agent,
  }) => {
    const link = await controllableConnection(page);
    const { b, device, header, expectUntouched } = await twoSongs(page, agent);
    const connection = page.getByRole("status", { name: "Engine connection" });
    await header.click();
    const field = await typeDecay(page, { device }, drumOf("kick"), "1234");
    link.setOffline(true);
    await expect(connection).not.toHaveText("Connected");
    await agent.call("project.open", { path: b.path });
    link.setOffline(false);
    await expect(connection).toHaveText("Connected", { timeout: 15_000 });
    await expect(page.getByTestId(`track-header-${b.trackId}`)).toContainText("Song B");
    await field.press("Enter");
    await expect(field).toHaveCount(0);
    await expect(statusOf(page)).toHaveText(NOT_SET);
    await expectUntouched(b.decay, "reconnected");
  });

  test("T-169 finding 3: is reported when the news of the other project comes only after it was sent", async ({
    page,
    agent,
  }) => {
    // Holds back what the engine tells the UI, as if the news were still on its way.
    let held: (() => void)[] | null = null;
    await page.routeWebSocket(engineUrl(), (ws) => {
      const server = ws.connectToServer();
      server.onMessage((message) => {
        if (held === null) ws.send(message);
        else held.push(() => ws.send(message));
      });
    });
    const { b, device, header, decay } = await twoSongs(page, agent);
    await header.click();
    const field = await typeDecay(page, { device }, drumOf("kick"), "1234");
    held = [];
    await agent.call("project.open", { path: b.path });
    await field.press("Enter");
    // Only the engine could refuse it: the UI does not know of the other project yet.
    await expect.poll(decay).toBe(1234);
    for (const deliver of held) deliver();
    held = null;
    await expect(field).toHaveCount(0);
    await expect(statusOf(page)).toHaveText(
      "Another project or version was opened at the same moment and may have got the typed value of Drum Synth Kick Decay: check it there.",
    );
  });
});

test("T-169 finding 2: holding Enter on a pad plays it once", async ({ page, agent }) => {
  const { deviceId, pad } = await openPanel(page, agent);
  const { heard, off } = await listen(agent, deviceId);
  await pad(drumOf("snare")).focus();
  for (let i = 0; i < 8; i += 1) {
    await page.keyboard.down("Enter"); // the second and later ones are repeats
    await page.waitForTimeout(60);
  }
  await page.keyboard.up("Enter");
  await expect.poll(() => heard.hits.length).toBeGreaterThan(0);
  await page.waitForTimeout(300);
  expect(heard.hits).toEqual([{ drum: "snare", velocity: 100 }]);
  await page.keyboard.press("Enter"); // the next press plays again
  await expect.poll(() => heard.hits.length).toBe(2);
  off();
});

test("T-169 the pads light up during playback, and only while the panel can be seen", async ({
  page,
  agent,
}) => {
  const traffic = watchTraffic(page);
  const { trackId, deviceId, device, pad } = await openPanel(page, agent);
  const { clip } = await agent.call("clip.createMidi", { trackId, start: 0, length: 4 });
  await agent.call("notes.add", {
    clipId: clip.id,
    notes: [
      { pitch: 36, start: 0, length: 0.25, velocity: 127 },
      { pitch: 39, start: 1, length: 0.25, velocity: 20 },
      { pitch: 49, start: 2, length: 0.25, velocity: 100 },
      { pitch: 60, start: 2, length: 0.25, velocity: 100 }, // no drum
    ],
  });
  const lights = await watchLights(page);
  await expect.poll(() => [...traffic.watched]).toEqual([deviceId]);
  await agent.call("transport.play", {});
  const lit: Record<string, number> = {};
  await expect
    .poll(async () => {
      for (const [drum, light] of Object.entries(await lights())) lit[drum] = Math.max(lit[drum] ?? 0, light);
      return Object.keys(lit);
    })
    .toEqual(["kick", "clap", "cymbal"]);
  // Selecting is for the user: playback does not do it.
  await expect(pad(drumOf("kick"))).toHaveAttribute("aria-pressed", "true");
  expect(lit["kick"]).toBeGreaterThan(0.95);
  expect(lit["clap"]).toBeGreaterThan(0.3);
  expect(lit["clap"]).toBeLessThan(0.6); // a soft hit
  // The light goes out again, although the cymbal rings on.
  await expect
    .poll(() =>
      pad(drumOf("cymbal"))
        .locator(".drum-pad-light")
        .evaluate((light) => getComputedStyle(light).opacity),
    )
    .toBe("0");
  await agent.call("transport.stop", {});

  // A hit in the picture.
  await agent.call("transport.setLoop", { enabled: true, start: 0, length: 0.5 });
  await agent.call("transport.play", {});
  await expect.poll(async () => (await lights())["kick"] ?? 0, { intervals: [20] }).toBeGreaterThan(0.95);
  await screenshot(page, "playing.png");
  await agent.call("transport.stop", {});

  await device.getByRole("button", { name: "Show Drum Synth panel" }).click();
  await expect.poll(() => [...traffic.watched]).toEqual([]);
});

test("T-169 the decay point follows the pointer, also outside the graph, in one undo step", async ({
  page,
  agent,
}) => {
  const panel = await openPanel(page, agent);
  const { trackId, deviceId, pad, value, point, pointX, waveform, drawing } = panel;
  for (const [id, dx] of [
    ["kick", -40],
    ["clap", 30],
    ["cymbal", -60],
  ] as const) {
    const drum = drumOf(id);
    await pad(drum).click();
    const first = await drawing(drum);
    const start = await value(`${id}Decay`);
    const before = await mark(agent, trackId);
    const { y, height } = await panel.plot(drum);
    const x = await pointX(drum);
    await page.mouse.move(x, y + height / 2);
    await page.mouse.down();
    // It follows from the first pixels on.
    await page.mouse.move(x + Math.sign(dx) * 5, y + height / 2);
    await expect.poll(() => value(`${id}Decay`), id).not.toBe(start);
    await page.mouse.move(x + dx, y + height / 2, { steps: 6 });
    await expect.poll(async () => Math.abs((await pointX(drum)) - x - dx), id).toBeLessThan(1);
    if (id === "clap") {
      // An agent's change of what comes before the decay does not move it.
      const { width } = await panel.plot(drum);
      const decayAt = (px: number): number => start + (px * 400) / width; // the axis is 400 ms long
      const expectDecayAt = (px: number) =>
        expect.poll(async () => Math.abs((await value("clapDecay")) - decayAt(px))).toBeLessThan(0.2);
      await expectDecayAt(dx); // the engine has taken the last value of the drag
      await set(agent, deviceId, { clapSpread: 25 });
      await page.mouse.move(x + dx + 1, y + height / 2);
      await expectDecayAt(dx + 1);
      await page.mouse.up();
      await expect(waveform).not.toHaveAttribute("d", first);
      continue;
    }
    await expect(waveform, id).not.toHaveAttribute("d", first);
    await page.mouse.up();
    await expectOneStep(agent, before, true);
    await expect(waveform, id).toHaveAttribute("d", first);
    expect(await value(`${id}Decay`)).toBe(start);
  }

  // To both limits.
  const kick = drumOf("kick");
  await pad(kick).click();
  const { x, y, width, height } = await panel.plot(kick);
  const drag = async (to: number): Promise<void> => {
    await page.mouse.move(await pointX(kick), y + height / 2);
    await page.mouse.down();
    await page.mouse.move(to, y + height / 2, { steps: 10 });
    await page.mouse.up();
  };
  await drag(x - 20);
  await expect.poll(() => value("kickDecay")).toBe(50);
  await screenshot(page, "kick-shortest.png");
  await expect.poll(async () => (await pointX(kick)) - x).toBeGreaterThan(width * 0.9); // the axis has followed
  await set(agent, deviceId, { kickDecay: 1400 });
  await expect.poll(async () => (await pointX(kick)) - x).toBeLessThan(width * 0.95);
  await drag(x + width * 2.2);
  await expect.poll(() => value("kickDecay")).toBe(3000);

  // Keys, as on every slider.
  await point(kick).focus();
  await page.keyboard.press("Delete");
  await expect.poll(() => value("kickDecay")).toBe(550);
  await page.keyboard.press("ArrowRight");
  await expect.poll(() => value("kickDecay")).toBeGreaterThan(560);
});

test("T-169 every parameter has its control under its pad, in view at 1280 px and with whole texts", async ({
  page,
  agent,
}) => {
  const { deviceId, device, pad } = await openPanel(page, agent);
  const { parameters } = await agent.call("device.listParameters", { deviceId });
  expect(parameters).toHaveLength(50);
  // The longest numbers.
  await set(
    agent,
    deviceId,
    Object.fromEntries(
      parameters.map(({ id, unit, minValue = 0, maxValue = 0 }) => [
        id,
        unit === "Hz" || unit === "ms" ? maxValue - 0.1 : minValue,
      ]),
    ),
  );
  const list = page.locator(".device-list");
  const view = await list.boundingBox();
  if (view === null) throw new Error("no device list");
  const reached: string[] = [];
  for (const drum of DRUMS) {
    await pad(drum).click();
    for (const { id, name } of parameters.filter((parameter) =>
      parameterIdsOf(drum).includes(parameter.id),
    )) {
      const control = device.getByTestId(`parameter-${deviceId}-${id}`);
      await expect(control, name).toHaveAttribute("aria-label", `Drum Synth ${name}`);
      const box = await control.boundingBox();
      if (box === null) throw new Error(`${name} is not visible`);
      expect(box.x + box.width, name).toBeLessThanOrEqual(view.x + view.width);
      expect(box.y + box.height, name).toBeLessThanOrEqual(view.y + view.height);
      reached.push(id);
    }
    const cut = await device
      .locator(".value-number, .device-parameter-name, .drum-pad-name")
      .evaluateAll((texts) =>
        texts
          .filter((text) => text.scrollWidth > text.clientWidth && text.clientWidth > 0)
          .map((text) => text.textContent),
      );
    expect(cut, drum.name).toEqual([]);
  }
  expect(reached.sort()).toEqual(parameters.map(({ id }) => id).sort());
  expect(await list.evaluate((element) => element.scrollWidth - element.clientWidth)).toBe(0);
  const parametersBox = device.getByRole("group", { name: "Drum Synth parameters" });
  expect(await parametersBox.evaluate((element) => element.scrollHeight - element.clientHeight)).toBe(0);
  await screenshot(page, "longest-texts.png");

  // Bypassed, the drawing is grey.
  await agent.call("device.setBypass", { deviceId, bypassed: true });
  await expect(device.locator(".graph-curve")).toHaveCSS("filter", "grayscale(1)");
  await agent.call("device.setBypass", { deviceId, bypassed: false });

  // A narrow window: the device keeps its width, and its list scrolls to every part of it.
  await page.setViewportSize({ width: 900, height: 720 });
  await agent.call("device.loadPreset", { deviceId, presetId: "program:2" });
  await pad(drumOf("snare")).click();
  await screenshot(page, "narrow.png");
  const last = device.getByTestId(`parameter-${deviceId}-snarePan`);
  await last.scrollIntoViewIfNeeded();
  await expect(last).toBeInViewport();
  await screenshot(page, "narrow-end.png");
});
