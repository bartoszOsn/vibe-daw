import { mkdirSync } from "node:fs";
import { dirname, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { expect, openUi, test } from "./fixtures";

const screenshotDir = resolve(dirname(fileURLToPath(import.meta.url)), "..", "test-results");

test("T-124 a track shows the color set with track.setColor, and so does its copy", async ({
  page,
  agent,
}) => {
  await openUi(page);
  const { track } = await agent.call("track.create", { kind: "audio", name: "Lead" });
  const rows = page.getByRole("list", { name: "Tracks" }).getByRole("listitem");
  const color = (index: number) =>
    rows.nth(index).evaluate((row) => row.style.getPropertyValue("--track-color"));
  await expect(rows).toHaveCount(1);
  const defaultColor = await color(0);
  expect(defaultColor).toContain("--track-palette-");

  await agent.call("track.setColor", { trackId: track.id, color: "#3fa9f5" });
  await expect.poll(() => color(0)).toBe("#3FA9F5");
  await agent.call("track.duplicate", { trackIds: [track.id] });
  await expect(rows).toHaveCount(2);
  expect(await color(1)).toBe("#3FA9F5");
  mkdirSync(screenshotDir, { recursive: true });
  await page.screenshot({ path: resolve(screenshotDir, "T-124-color.png") });

  await agent.call("edit.undo", {});
  await agent.call("edit.undo", {});
  await expect.poll(() => color(0)).toBe(defaultColor);
});

// The plain display of a group; folding and nesting in the arrangement come with T-160.
test("T-122 the UI shows a project with a group and keeps working", async ({ page, agent }) => {
  const errors: string[] = [];
  page.on("pageerror", (error) => errors.push(error.message));
  await openUi(page);
  const { track: drums } = await agent.call("track.create", { kind: "midi", name: "Drums" });
  const { track: bass } = await agent.call("track.create", { kind: "audio", name: "Bass" });
  await agent.call("track.create", { kind: "return", name: "Reverb" });
  const { group } = await agent.call("track.group", { trackIds: [drums.id, bass.id], name: "Rhythm" });

  const rows = page.getByRole("list", { name: "Tracks" }).getByRole("listitem");
  await expect(rows).toHaveCount(4);
  await expect(rows.nth(0)).toHaveAttribute("data-track-id", group.id);
  await expect(rows.nth(0)).toHaveAttribute("data-track-kind", "group");
  await expect(rows.nth(1)).toHaveAttribute("data-track-id", drums.id);
  await expect(rows.nth(2)).toHaveAttribute("data-track-id", bass.id);
  mkdirSync(screenshotDir, { recursive: true });
  await page.screenshot({ path: resolve(screenshotDir, "T-122-group.png") });
  await page.getByRole("tab", { name: "Mixer" }).click();
  await expect(page.getByRole("region", { name: "Mixer" })).toContainText("Rhythm");
  await page.screenshot({ path: resolve(screenshotDir, "T-122-group-mixer.png") });

  // Ungrouping from the agent and undoing it reach the UI like every other change.
  await agent.call("track.ungroup", { trackId: group.id });
  await expect(rows).toHaveCount(3);
  await agent.call("edit.undo", {});
  await expect(rows).toHaveCount(4);
  await expect(rows.nth(0)).toHaveAttribute("data-track-id", group.id);
  expect(errors).toEqual([]);
});

test("T-123 a group has a send knob and a meter in the mixer, and deleting it selects the next track", async ({
  page,
  agent,
}) => {
  await openUi(page);
  const { track: synth } = await agent.call("track.create", { kind: "midi", name: "Synth" });
  await agent.call("device.addInstrument", { trackId: synth.id });
  const { clip } = await agent.call("clip.createMidi", { trackId: synth.id, start: 0, length: 16 });
  await agent.call("notes.add", { clipId: clip.id, notes: [{ pitch: 60, start: 0, length: 16 }] });
  const { track: last } = await agent.call("track.create", { kind: "audio", name: "Last" });
  const { track: room } = await agent.call("track.create", { kind: "return", name: "Room" });
  const { group } = await agent.call("track.group", { trackIds: [synth.id], name: "Bus" });

  await page.getByRole("tab", { name: "Mixer" }).click();
  const knob = page.getByRole("region", { name: "Mixer" }).getByRole("slider", { name: "Bus send to Room" });
  await knob.focus();
  await page.keyboard.press("End");
  const groupSends = async () => {
    const { tracks } = await agent.call("track.list", {});
    return tracks.find((track) => track.id === group.id)?.sends;
  };
  await expect.poll(groupSends).toEqual([{ returnTrackId: room.id, levelDb: 6, preFader: false }]);

  await agent.call("transport.play", {});
  await expect
    .poll(async () => {
      const { tracks } = await agent.call("mixer.getMeters", {});
      return tracks.find((meter) => meter.trackId === group.id)?.peakDb ?? -160;
    })
    .toBeGreaterThan(-40);
  await expect(page.getByTestId(`mixer-meter-${group.id}`)).toBeVisible();
  mkdirSync(screenshotDir, { recursive: true });
  await page.screenshot({ path: resolve(screenshotDir, "T-123-group-mixer.png") });
  await agent.call("transport.stop", {});

  const rows = page.getByRole("list", { name: "Tracks" }).getByRole("listitem");
  await rows.nth(0).getByText("Bus", { exact: true }).click();
  await page.keyboard.press("Delete");
  await expect(rows).toHaveCount(2);
  await expect(rows.nth(0)).toHaveAttribute("data-track-id", last.id);
  await expect(page.getByTestId(`track-header-${last.id}`)).toHaveAttribute("data-selected", "true");
  await page.keyboard.press("Control+z");
  await expect(rows).toHaveCount(4);
});

test("T-123 dragging and Alt+Arrow move a group with its tracks, and never misplace a track at a group", async ({
  page,
  agent,
}) => {
  const ids: Record<string, string> = {};
  for (const name of ["a", "b", "C", "D", "E"])
    ids[name] = (await agent.call("track.create", { kind: "midi", name })).track.id;
  const idOf = (name: string): string => {
    const id = ids[name];
    if (id === undefined) throw new Error(`no track ${name}`);
    return id;
  };
  ids.G = (await agent.call("track.group", { trackIds: [idOf("a"), idOf("b")], name: "G" })).group.id;
  await page.setViewportSize({ width: 1280, height: 1000 }); // all rows in view
  await openUi(page);

  const rows = page.getByRole("list", { name: "Tracks" }).getByRole("listitem");
  const marked = page.locator("[data-drop]");
  /** The engine's order; tracks in a group as "group/track". */
  const order = async (): Promise<string> => {
    const { tracks } = await agent.call("track.list", {});
    const nameOf = (id: string): string => tracks.find((track) => track.id === id)?.name ?? "?";
    return tracks
      .map(({ name, parentId }) => (parentId === undefined ? name : `${nameOf(parentId)}/${name}`))
      .join(" ");
  };
  const expectOrder = async (expected: string): Promise<void> => {
    await expect.poll(order).toBe(expected);
    await expect(rows.locator(".track-name")).toHaveText(
      expected.split(" ").map((name) => name.replace(/.*\//, "")),
    );
  };
  /** Drags a header to the gap above row `gap`; the marker must be there, or nowhere if `moves` is false. */
  const drag = async (name: string, gap: number, moves: boolean): Promise<void> => {
    const from = await page.getByTestId(`track-header-${idOf(name)}`).boundingBox();
    const below = await rows.nth(gap).boundingBox();
    if (from === null || below === null) throw new Error("no layout");
    const x = from.x + 40;
    await page.mouse.move(x, from.y + from.height / 2);
    await page.mouse.down();
    await page.mouse.move(x, below.y + below.height * 0.25, { steps: 8 });
    await expect(page.locator("[data-drag-source]")).toHaveCount(1);
    if (moves) await expect(rows.nth(gap)).toHaveAttribute("data-drop", "before");
    await expect(marked).toHaveCount(moves ? 1 : 0);
    await page.mouse.up();
    await expect(page.locator("[data-drag-source]")).toHaveCount(0);
  };

  await expectOrder("G G/a G/b C D E");
  await drag("G", 4, true); // between C and D
  await expectOrder("C G G/a G/b D E");
  await drag("G", 5, true); // between D and E
  await expectOrder("C D G G/a G/b E");
  await drag("G", 0, true);
  await expectOrder("G G/a G/b C D E");

  // Gaps inside the dragged group, inside another group and outside the track's own group: no marker, no
  // command and no error. A command still on its way would show in the orders checked after the next moves.
  await drag("G", 2, false);
  await drag("D", 1, false);
  await drag("D", 2, false);
  await drag("a", 5, false);
  await drag("b", 0, false);
  await expectOrder("G G/a G/b C D E");
  await expect(page.getByRole("alert")).toHaveCount(0);

  await drag("D", 3, true); // below the group's last track: outside the group
  await expectOrder("G G/a G/b D C E");
  await drag("b", 1, true); // within the group
  await expectOrder("G G/b G/a D C E");

  // Alt+Arrow moves a group past one track and a track past a whole group, and stops at a group's edge.
  const press = async (name: string, key: string): Promise<void> => {
    const header = page.getByTestId(`track-header-${idOf(name)}`);
    await header.focus();
    await page.keyboard.press(key);
    await expect(header).toBeFocused();
  };
  await press("G", "Alt+ArrowDown");
  await expectOrder("D G G/b G/a C E");
  await press("C", "Alt+ArrowUp");
  await expectOrder("D C G G/b G/a E");
  await press("a", "Alt+ArrowDown");
  await press("b", "Alt+ArrowUp");
  await press("b", "Alt+ArrowDown");
  await expectOrder("D C G G/a G/b E");
  await expect(page.getByRole("alert")).toHaveCount(0);
});
