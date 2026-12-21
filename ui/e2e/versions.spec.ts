// T-082: the Versions tab of the bottom panel (save, list, switch, A/B pair, differences) and the transport bar's
// A/B button, against the real engine. The agent client checks the engine's state (version.list, project.get).
import { existsSync, mkdirSync, mkdtempSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import type { Locator, Page } from "@playwright/test";
import type { EngineClient } from "../src/engine/rpcClient";
import { expect, openUi, test } from "./fixtures";

const repoRoot = resolve(dirname(fileURLToPath(import.meta.url)), "../..");
const reportDir = resolve(repoRoot, "docs/reports/T-082");

let tempRoot = "";
test.beforeAll(() => {
  // The engine runs on this machine, so it can write here.
  tempRoot = mkdtempSync(join(tmpdir(), "vibe-e2e-t082-"));
});
test.afterAll(() => {
  rmSync(tempRoot, { recursive: true, force: true });
});

let projectCount = 0;
/** Saves the agent's new project into its own folder (versions need a saved project). */
async function saveProject(agent: EngineClient): Promise<void> {
  projectCount += 1;
  await agent.call("project.save", { path: join(tempRoot, `Song ${String(projectCount)}.vibe`) });
}

async function openVersions(page: Page): Promise<Locator> {
  await page.getByRole("tab", { name: "Versions" }).click();
  await expect(page.getByRole("tab", { name: "Versions" })).toHaveAttribute("aria-selected", "true");
  return page.getByRole("tabpanel", { name: "Versions" });
}

async function saveVersion(panel: Locator, name: string, note?: string): Promise<void> {
  const form = panel.getByRole("form", { name: "Save version" });
  await form.getByLabel("Name").fill(name);
  if (note !== undefined) await form.getByLabel("Note (optional)").fill(note);
  await form.getByRole("button", { name: "Save version" }).click();
  await expect(panel.getByRole("status")).toContainText(`Saved v`);
  await expect(panel.getByRole("row").filter({ hasText: name })).toHaveCount(1);
}

function abButton(page: Page): Locator {
  return page.getByRole("group", { name: "Transport" }).getByTestId("ab-toggle");
}

test("T-082 the Versions tab asks to save a never-saved project first", async ({ page, agent }) => {
  await openUi(page);
  await agent.call("track.create", { kind: "midi" });
  const panel = await openVersions(page);
  await expect(panel.getByTestId("versions-unsaved")).toContainText("Save the project first");
  await expect(abButton(page)).toBeDisabled();
  await expect(abButton(page)).toHaveAccessibleName("A/B: not set");
  await expect(page.getByRole("alert")).toHaveCount(0);
});

test("T-082 AC1 saving and switching versions in the panel give the expected version.list and project.get", async ({
  page,
  agent,
}) => {
  await openUi(page);
  await agent.call("track.create", { kind: "midi", name: "Keys" });
  await saveProject(agent);
  const first = await agent.call("project.get", {});
  const panel = await openVersions(page);
  await expect(panel.getByText("No versions yet")).toBeVisible();

  await saveVersion(panel, "Intro", "Just the keys");
  await agent.call("transport.setTempo", { tempoBpm: 100 });
  await agent.call("track.create", { kind: "audio", name: "Drums" });
  await saveVersion(panel, "With drums");
  const second = await agent.call("project.get", {});

  let list = await agent.call("version.list", {});
  expect(list.versions.map(({ id, name, note, auto }) => ({ id, name, note, auto }))).toEqual([
    { id: "v1", name: "Intro", note: "Just the keys", auto: false },
    { id: "v2", name: "With drums", note: undefined, auto: false },
  ]);
  expect(list.current).toBe("v2");
  // Newest first, with the timestamps and the current marker.
  const rows = panel.locator("tbody tr");
  await expect(rows).toHaveCount(2);
  await expect(rows.nth(0)).toHaveAttribute("data-version-id", "v2");
  await expect(rows.nth(0)).toHaveAttribute("aria-current", "true");
  await expect(rows.nth(1)).toContainText("Just the keys");
  await expect(rows.nth(1).locator(".versions-time")).toHaveText(/^\d{4}-\d{2}-\d{2} \d{2}:\d{2}$/);

  await panel.getByRole("button", { name: "Switch to v1 · Intro" }).click();
  await expect(panel.getByRole("status")).toHaveText("Switched to v1 · Intro.");
  list = await agent.call("version.list", {});
  expect(list.versions.map((version) => version.id)).toEqual(["v1", "v2"]); // no unsaved changes, no auto version
  expect(list.current).toBe("v1");
  const switched = await agent.call("project.get", {});
  expect(switched.tempoBpm).toBe(first.tempoBpm);
  expect(switched.tracks).toEqual(first.tracks);
  await expect(page.getByRole("list", { name: "Tracks" }).getByRole("listitem")).toHaveCount(1);
  await expect(panel.locator('tr[data-version-id="v1"]')).toHaveAttribute("aria-current", "true");

  // Unsaved changes are kept as an automatic version before switching.
  await agent.call("track.create", { kind: "midi", name: "Sketch" });
  await panel.getByRole("button", { name: "Switch to v2 · With drums" }).click();
  await expect(panel.getByRole("status")).toContainText("Unsaved changes were kept as v3");
  list = await agent.call("version.list", {});
  expect(list.versions.map((version) => [version.id, version.auto])).toEqual([
    ["v1", false],
    ["v2", false],
    ["v3", true],
  ]);
  expect(list.current).toBe("v2");
  expect((await agent.call("project.get", {})).tracks).toEqual(second.tracks);
  await expect(panel.locator("tbody tr")).toHaveCount(3);
  await expect(panel.locator('tr[data-version-id="v3"]')).toContainText("auto");
});

test("T-082 AC2 the A/B button toggles the active slot and shows which one is active", async ({
  page,
  agent,
}) => {
  await openUi(page);
  await saveProject(agent);
  const panel = await openVersions(page);
  await saveVersion(panel, "Slow");
  await agent.call("transport.setTempo", { tempoBpm: 90 });
  await saveVersion(panel, "Fast");
  const button = abButton(page);
  await expect(button).toBeDisabled();

  const ab = panel.getByRole("region", { name: "A/B comparison" });
  await ab.getByLabel("A", { exact: true }).selectOption("v1");
  await ab.getByLabel("B", { exact: true }).selectOption("v2");
  await ab.getByRole("button", { name: "Set A/B" }).click();

  // The open state is v2 (just saved), so slot B becomes active without loading anything (version.setAB).
  await expect(button).toBeEnabled();
  await expect(button).toHaveAccessibleName("A/B: B active");
  await expect(button).toHaveAttribute("data-active-slot", "b");
  await expect(button.locator('[data-active="true"]')).toHaveText("B");
  let project = await agent.call("project.get", {});
  expect(project.ab).toEqual({ a: "v1", b: "v2", active: "b" });
  expect(project.tempoBpm).toBe(90);
  await expect(panel.locator('tr[data-version-id="v1"] .versions-badge-slot')).toHaveText("A");
  await expect(panel.locator('tr[data-version-id="v2"] .versions-badge-slot')).toHaveText("B");

  // The tooltip names the versions (the list is shared with the Versions panel).
  await expect(button).toHaveAttribute("title", "Playing B (v2 · Fast). Click to switch to A (v1 · Slow).");

  await button.click();
  await expect(button).toHaveAccessibleName("A/B: A active");
  await expect(button).toHaveAttribute("data-active-slot", "a");
  await expect(button.locator('[data-active="true"]')).toHaveText("A");
  await expect(button).toHaveAttribute("title", "Playing A (v1 · Slow). Click to switch to B (v2 · Fast).");
  project = await agent.call("project.get", {});
  expect(project.ab).toEqual({ a: "v1", b: "v2", active: "a" });
  expect(project.tempoBpm).toBe(120);
  await expect(page.getByRole("group", { name: "Transport" }).getByLabel("Tempo")).toHaveValue("120.00");

  await button.click();
  await expect(button).toHaveAccessibleName("A/B: B active");
  project = await agent.call("project.get", {});
  expect(project.ab?.active).toBe("b");
  expect(project.tempoBpm).toBe(90);
  await expect(page.getByRole("group", { name: "Transport" }).getByLabel("Tempo")).toHaveValue("90.00");

  // An agent's toggle shows up too.
  await agent.call("version.toggleAB", {});
  await expect(button).toHaveAccessibleName("A/B: A active");
  await expect(button).toHaveAttribute("data-active-slot", "a");
});

test("T-082 AC3 the differences view shows the version.diff summary (screenshot)", async ({
  page,
  agent,
}) => {
  await page.setViewportSize({ width: 1280, height: 800 });
  await openUi(page);
  const { track } = await agent.call("track.create", { kind: "midi", name: "Bass" });
  await agent.call("clip.createMidi", { trackId: track.id, start: 0, length: 4 });
  await saveProject(agent);
  const panel = await openVersions(page);
  await saveVersion(panel, "First idea", "Bass line only");
  await agent.call("transport.setTempo", { tempoBpm: 100 });
  await agent.call("track.create", { kind: "audio", name: "Drums" });
  await agent.call("mixer.setVolume", { trackId: track.id, volumeDb: -6 });
  await saveVersion(panel, "Slower with drums");

  const compare = panel.getByRole("region", { name: "Compare versions" });
  await compare.getByLabel("From").selectOption("v1");
  await compare.getByLabel("To").selectOption("v2");
  await compare.getByRole("button", { name: "Show differences" }).click();

  const expected = await agent.call("version.diff", { from: "v1", to: "v2" });
  expect(expected.changeCount).toBeGreaterThanOrEqual(3);
  await expect(compare.getByTestId("version-diff-summary")).toHaveText(expected.summary);
  await expect(compare.getByRole("list", { name: "Changes" }).getByRole("listitem")).toHaveText(
    expected.changes.map((change) => change.description),
  );
  await expect(compare.getByTestId("version-diff")).toContainText(
    `From v1 · First idea to v2 · Slower with drums: ${String(expected.changeCount)} changes`,
  );

  mkdirSync(reportDir, { recursive: true });
  await page.screenshot({ path: resolve(reportDir, "versions-diff.png") });

  // Against the current state: no changes since v2.
  await compare.getByLabel("From").selectOption("v2");
  await compare.getByLabel("To").selectOption("current");
  await compare.getByRole("button", { name: "Show differences" }).click();
  await expect(compare.getByTestId("version-diff-summary")).toHaveText("No changes");
  await expect(compare.getByTestId("version-diff-outdated")).toHaveCount(0);
});

test("T-082 a diff against the current state is marked outdated after the project changes", async ({
  page,
  agent,
}) => {
  await openUi(page);
  await saveProject(agent);
  const panel = await openVersions(page);
  await saveVersion(panel, "One");
  await agent.call("transport.setTempo", { tempoBpm: 100 });
  await saveVersion(panel, "Two");
  const compare = panel.getByRole("region", { name: "Compare versions" });

  // Between two versions: still true after a change.
  await compare.getByLabel("From").selectOption("v1");
  await compare.getByLabel("To").selectOption("v2");
  await compare.getByRole("button", { name: "Show differences" }).click();
  await expect(compare.getByTestId("version-diff")).toContainText("From v1 · One to v2 · Two");
  await agent.call("transport.setTempo", { tempoBpm: 110 });
  await expect(page.getByRole("group", { name: "Transport" }).getByLabel("Tempo")).toHaveValue("110.00");
  await expect(compare.getByTestId("version-diff-outdated")).toHaveCount(0);

  // Against the current state: marked outdated by the next change, until shown again.
  await compare.getByLabel("From").selectOption("v2");
  await compare.getByLabel("To").selectOption("current");
  await compare.getByRole("button", { name: "Show differences" }).click();
  await expect(compare.getByTestId("version-diff")).toContainText("From v2 · Two to Current state");
  await expect(compare.getByTestId("version-diff-outdated")).toHaveCount(0);
  await agent.call("track.create", { kind: "midi", name: "Later" });
  await expect(compare.getByTestId("version-diff-outdated")).toContainText("The project changed since");
  await expect(compare.getByTestId("version-diff")).toHaveAttribute("data-outdated", "true");
  await compare.getByRole("button", { name: "Show differences" }).click();
  await expect(compare.getByTestId("version-diff-outdated")).toHaveCount(0);
  const expected = await agent.call("version.diff", { from: "v2", to: "current" });
  await expect(compare.getByTestId("version-diff-summary")).toHaveText(expected.summary);
});

test("T-082 an engine error of a version command is shown in the app's alert", async ({ page, agent }) => {
  await openUi(page);
  await saveProject(agent);
  const panel = await openVersions(page);
  await saveVersion(panel, "Gone soon");
  await saveVersion(panel, "Stays");
  // Another program deletes v1 behind the panel's back: the list still shows it until it is read again.
  const { path } = await agent.call("project.get", {});
  if (path === undefined) throw new Error("the project has no path");
  const v1 = join(path, "versions", "v1");
  expect(existsSync(v1)).toBe(true);
  rmSync(v1, { recursive: true, force: true });

  await panel.getByRole("button", { name: "Switch to v1 · Gone soon" }).click();
  const alert = page.getByRole("alert");
  await expect(alert).toContainText("Could not switch to v1");
  await expect(alert).toContainText('No version with id "v1"');
  // The list is read again after the failure, and nothing changed.
  await expect(panel.locator("tbody tr")).toHaveCount(1);
  await expect(panel.locator('tr[data-version-id="v2"]')).toHaveAttribute("aria-current", "true");
  expect((await agent.call("version.list", {})).current).toBe("v2");
});

test("T-082 the panel and the A/B button share one in-flight flag", async ({ page, agent }) => {
  await openUi(page);
  await saveProject(agent);
  const panel = await openVersions(page);
  await saveVersion(panel, "Slow");
  await agent.call("transport.setTempo", { tempoBpm: 90 });
  await saveVersion(panel, "Fast");
  await agent.call("version.setAB", { a: "v1", b: "v2" });
  const button = abButton(page);
  await expect(button).toHaveAccessibleName("A/B: B active");
  await expect(panel.getByRole("button", { name: "Switch to v1 · Slow" })).toBeEnabled();

  // In one task (React renders a click's update in a microtask): no engine reply, which arrives in a later task,
  // can come in between, so the second click meets a running command.
  const afterToggle = await page.evaluate(async () => {
    const toggle = document.querySelector<HTMLButtonElement>('[data-testid="ab-toggle"]');
    const switchButton = document.querySelector<HTMLButtonElement>(
      'tr[data-version-id="v2"] .versions-switch',
    );
    if (toggle === null || switchButton === null) throw new Error("buttons not found");
    toggle.click();
    for (let i = 0; i < 10; i += 1) await Promise.resolve();
    const disabled = { switch: switchButton.disabled };
    switchButton.click(); // must not be sent while the toggle runs
    return disabled;
  });
  expect(afterToggle.switch).toBe(true);
  await expect(button).toHaveAccessibleName("A/B: A active");
  await expect(panel.getByRole("button", { name: "Switch to v1 · Slow" })).toBeEnabled();
  await expect(button).toBeEnabled();
  let project = await agent.call("project.get", {});
  expect(project.ab).toEqual({ a: "v1", b: "v2", active: "a" });
  expect(project.tempoBpm).toBe(120);
  await expect(panel.getByRole("status")).not.toContainText("Switched");

  // And the other way round: a running switch disables the A/B button.
  const afterSwitch = await page.evaluate(async () => {
    const toggle = document.querySelector<HTMLButtonElement>('[data-testid="ab-toggle"]');
    const switchButton = document.querySelector<HTMLButtonElement>(
      'tr[data-version-id="v2"] .versions-switch',
    );
    if (toggle === null || switchButton === null) throw new Error("buttons not found");
    switchButton.click();
    for (let i = 0; i < 10; i += 1) await Promise.resolve();
    const disabled = toggle.disabled;
    toggle.click(); // must not be sent while the switch runs
    return disabled;
  });
  expect(afterSwitch).toBe(true);
  await expect(panel.getByRole("status")).toHaveText("Switched to v2 · Fast.");
  await expect(button).toBeEnabled();
  project = await agent.call("project.get", {});
  expect(project.tempoBpm).toBe(90);
  expect(project.ab?.active).toBe("b");
});
