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
