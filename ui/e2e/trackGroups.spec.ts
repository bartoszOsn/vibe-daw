import { mkdirSync } from "node:fs";
import { dirname, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { expect, openUi, test } from "./fixtures";

const screenshotDir = resolve(dirname(fileURLToPath(import.meta.url)), "..", "test-results");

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
