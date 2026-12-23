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
