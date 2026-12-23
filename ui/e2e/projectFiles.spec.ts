// T-034: undo/redo shortcuts, the File and Edit menus and the window title with the unsaved-changes marker.
import { mkdtempSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import type { Page } from "@playwright/test";
import type { EngineClient } from "../src/engine/rpcClient";
import { engineUrl, expect, openUi, test } from "./fixtures";

let tempRoot = "";
test.beforeAll(() => {
  // The engine runs on this machine, so it can write here.
  tempRoot = mkdtempSync(join(tmpdir(), "vibe-e2e-t034-"));
});
test.afterAll(() => {
  rmSync(tempRoot, { recursive: true, force: true });
});

async function trackList(agent: EngineClient): Promise<unknown> {
  return (await agent.call("track.list", {})).tracks;
}

async function chooseMenuItem(page: Page, menu: "File" | "Edit", item: string | RegExp): Promise<void> {
  await page
    .getByRole("navigation", { name: "Application menu" })
    .getByRole("button", { name: menu })
    .click();
  await page.getByRole("menu", { name: menu }).getByRole("menuitem", { name: item }).click();
}

async function enterPath(page: Page, title: string, path: string, button: string): Promise<void> {
  const dialog = page.getByRole("dialog", { name: title });
  await expect(dialog).toBeVisible();
  await dialog.getByRole("textbox", { name: "Project folder" }).fill(path);
  await dialog.getByRole("button", { name: button, exact: true }).click();
  await expect(dialog).toBeHidden();
}

test("T-034 AC1 create track, Ctrl+Z, Ctrl+Shift+Z leaves exactly the states before/after in track.list", async ({
  page,
  agent,
}) => {
  await openUi(page);
  const before = await trackList(agent);
  expect(before).toEqual([]);

  await page.getByRole("button", { name: "Add MIDI track" }).click();
  await expect.poll(async () => ((await trackList(agent)) as unknown[]).length).toBe(1);
  const after = await trackList(agent);

  await page.keyboard.press("Control+z");
  await expect.poll(async () => trackList(agent)).toEqual(before);
  await expect(page.getByRole("list", { name: "Tracks" }).getByRole("listitem")).toHaveCount(0);

  await page.keyboard.press("Control+Shift+Z");
  await expect.poll(async () => trackList(agent)).toEqual(after);
  await expect(page.getByRole("list", { name: "Tracks" }).getByRole("listitem")).toHaveCount(1);

  // Ctrl+Y is redo too.
  await page.keyboard.press("Control+z");
  await expect.poll(async () => trackList(agent)).toEqual(before);
  await page.keyboard.press("Control+y");
  await expect.poll(async () => trackList(agent)).toEqual(after);
});

test("T-034 AC1 Edit menu shows the undo and redo step names and runs them", async ({ page, agent }) => {
  await openUi(page);
  const before = await trackList(agent);
  await agent.call("track.create", { kind: "audio" });
  const after = await trackList(agent);

  await chooseMenuItem(page, "Edit", "Undo track.create");
  await expect.poll(async () => trackList(agent)).toEqual(before);

  // Nothing left to undo: Undo is disabled; Redo names the step.
  await page
    .getByRole("navigation", { name: "Application menu" })
    .getByRole("button", { name: "Edit" })
    .click();
  const menu = page.getByRole("menu", { name: "Edit" });
  await expect(menu.getByRole("menuitem", { name: "Undo" })).toBeDisabled();
  await menu.getByRole("menuitem", { name: "Redo track.create" }).click();
  await expect(menu).toBeHidden();
  await expect.poll(async () => trackList(agent)).toEqual(after);
});

test("T-034 AC1 Ctrl+Z in a text field keeps the field's own undo and does not undo the project", async ({
  page,
  agent,
}) => {
  await openUi(page);
  await agent.call("track.create", { kind: "midi" });
  const after = await trackList(agent);
  await expect(page.getByRole("list", { name: "Tracks" }).getByRole("listitem")).toHaveCount(1);

  const tempo = page.getByRole("group", { name: "Transport" }).getByLabel("Tempo");
  await tempo.click();
  await page.keyboard.press("Control+z");
  await page.keyboard.press("Escape");
  // Give a (wrong) edit.undo time to arrive before checking that nothing changed.
  await page.waitForTimeout(300);
  expect(await trackList(agent)).toEqual(after);
});

test("T-034 AC2 Save As to a temp path, New, Open restores the project (project.get equal apart from path)", async ({
  page,
  agent,
}) => {
  await openUi(page);
  await agent.call("transport.setTempo", { tempoBpm: 97 });
  const { track } = await agent.call("track.create", { kind: "midi", name: "Lead" });
  const { clip } = await agent.call("clip.createMidi", { trackId: track.id, start: 4, length: 8 });
  await agent.call("notes.add", {
    clipId: clip.id,
    notes: [{ pitch: 64, start: 1, length: 2, velocity: 90 }],
  });
  await agent.call("track.create", { kind: "audio", name: "Drums" });
  await agent.call("transport.setLoop", { enabled: true, start: 4, length: 8 });
  const path = join(tempRoot, "Round Trip.vibe");

  await chooseMenuItem(page, "File", "Save As…");
  await enterPath(page, "Save project as", path, "Save");
  await expect.poll(async () => (await agent.call("project.get", {})).path).toBe(path);
  const saved = await agent.call("project.get", {});
  expect(saved.dirty).toBe(false);
  expect(saved.name).toBe("Round Trip");

  await chooseMenuItem(page, "File", "New");
  await expect.poll(async () => (await agent.call("project.get", {})).tracks).toEqual([]);
  await expect(page.getByRole("list", { name: "Tracks" }).getByRole("listitem")).toHaveCount(0);

  await chooseMenuItem(page, "File", "Open…");
  await enterPath(page, "Open project", path, "Open");
  await expect.poll(async () => (await agent.call("project.get", {})).tracks.length).toBe(2);
  const { path: openedPath, ...opened } = await agent.call("project.get", {});
  const { path: savedPath, ...expected } = saved;
  expect(opened).toEqual(expected);
  expect(openedPath).toBe(savedPath);
  await expect(page.getByRole("list", { name: "Tracks" }).getByRole("listitem")).toHaveCount(2);
  await expect(page).toHaveTitle("Round Trip — Vibe DAW");
});

test("T-034 AC2 Ctrl+S saves an opened project in place; errors from Open are shown", async ({
  page,
  agent,
}) => {
  await openUi(page);
  const path = join(tempRoot, "Shortcut.vibe");
  await agent.call("project.save", { path });
  await agent.call("track.create", { kind: "midi" });
  await expect(page).toHaveTitle("• Shortcut — Vibe DAW");

  await page.keyboard.press("Control+s");
  await expect.poll(async () => (await agent.call("project.get", {})).dirty).toBe(false);
  await expect(page).toHaveTitle("Shortcut — Vibe DAW");

  await chooseMenuItem(page, "File", "Open…");
  await enterPath(page, "Open project", join(tempRoot, "Missing.vibe"), "Open");
  await expect(page.getByRole("alert")).toContainText("Could not open project");
  expect((await agent.call("project.get", {})).path).toBe(path);
});

test("T-034 AC3 the page title shows the project name and an unsaved-changes marker", async ({
  page,
  agent,
}) => {
  await openUi(page);
  await expect(page).toHaveTitle("Untitled — Vibe DAW");

  // Any change makes the project dirty.
  await agent.call("track.create", { kind: "midi" });
  await expect(page).toHaveTitle("• Untitled — Vibe DAW");

  const path = join(tempRoot, "Title Song.vibe");
  await agent.call("project.save", { path });
  await expect(page).toHaveTitle("Title Song — Vibe DAW");
  expect((await agent.call("project.get", {})).dirty).toBe(false);

  await agent.call("transport.setTempo", { tempoBpm: 133 });
  await expect(page).toHaveTitle("• Title Song — Vibe DAW");

  // Undo back to the saved state is clean again; redo is a change again.
  await page.keyboard.press("Control+z");
  await expect(page).toHaveTitle("Title Song — Vibe DAW");
  await page.keyboard.press("Control+Shift+Z");
  await expect(page).toHaveTitle("• Title Song — Vibe DAW");

  await agent.call("project.open", { path });
  await expect(page).toHaveTitle("Title Song — Vibe DAW");
  await agent.call("track.create", { kind: "audio" });
  await expect(page).toHaveTitle("• Title Song — Vibe DAW");
  await agent.call("project.new", {});
  await expect(page).toHaveTitle("Untitled — Vibe DAW");
});

test("T-034 New and Open ask before discarding unsaved changes (in-app dialog)", async ({ page, agent }) => {
  await openUi(page);
  let dialogs = 0;
  page.on("dialog", (dialog) => {
    dialogs += 1;
    void dialog.dismiss();
  });
  await agent.call("track.create", { kind: "midi", name: "Keep me" });
  await expect(page).toHaveTitle("• Untitled — Vibe DAW");

  // Cancel keeps the project.
  await chooseMenuItem(page, "File", "New");
  const question = page.getByRole("alertdialog", { name: "Save changes?" });
  await expect(question).toContainText("Untitled");
  await question.getByRole("button", { name: "Cancel" }).click();
  await expect(question).toBeHidden();
  expect((await agent.call("track.list", {})).tracks.map((t) => t.name)).toEqual(["Keep me"]);

  // Save asks for a path first (never saved), then creates the new project.
  const path = join(tempRoot, "Before New.vibe");
  await chooseMenuItem(page, "File", "New");
  await question.getByRole("button", { name: "Save", exact: true }).click();
  await enterPath(page, "Save project as", path, "Save");
  await expect.poll(async () => (await agent.call("project.get", {})).tracks).toEqual([]);
  await agent.call("project.open", { path });
  expect((await agent.call("track.list", {})).tracks.map((t) => t.name)).toEqual(["Keep me"]);

  // Don't save discards the changes; Open then proceeds to the path dialog.
  await agent.call("track.rename", {
    trackId: (await agent.call("track.list", {})).tracks[0]?.id ?? "",
    name: "X",
  });
  await expect(page).toHaveTitle("• Before New — Vibe DAW");
  await chooseMenuItem(page, "File", "Open…");
  await question.getByRole("button", { name: "Don't save" }).click();
  await enterPath(page, "Open project", path, "Open");
  await expect(page).toHaveTitle("Before New — Vibe DAW");
  expect((await agent.call("track.list", {})).tracks.map((t) => t.name)).toEqual(["Keep me"]);

  expect(dialogs).toBe(0); // never window.confirm / prompt
});

test("T-034 review 2 New asks about unsaved changes the UI has not been told about yet", async ({
  page,
  agent,
}) => {
  // Hold back project.changed notifications, so the UI's cached project still reads clean.
  let holdChanges = true;
  await page.routeWebSocket(engineUrl(), (ws) => {
    const server = ws.connectToServer();
    server.onMessage((message) => {
      if (holdChanges && typeof message === "string" && message.includes('"project.changed"')) return;
      ws.send(message);
    });
  });
  await openUi(page);
  await expect(page).toHaveTitle("Untitled — Vibe DAW");
  await agent.call("track.create", { kind: "midi", name: "Agent's track" });
  expect((await agent.call("project.get", {})).dirty).toBe(true);
  await expect(page).toHaveTitle("Untitled — Vibe DAW"); // still the stale, clean state

  await chooseMenuItem(page, "File", "New");
  const question = page.getByRole("alertdialog", { name: "Save changes?" });
  await expect(question).toBeVisible();
  await question.getByRole("button", { name: "Cancel" }).click();
  await expect(question).toBeHidden();
  holdChanges = false;
  expect((await agent.call("track.list", {})).tracks.map((t) => t.name)).toEqual(["Agent's track"]);
});

test("T-034 review 5 an open dialog keeps focus and shortcuts away from the project behind it", async ({
  page,
  agent,
}) => {
  await openUi(page);
  await agent.call("track.create", { kind: "midi" });
  const after = await trackList(agent);
  await expect(page.getByRole("list", { name: "Tracks" }).getByRole("listitem")).toHaveCount(1);

  await chooseMenuItem(page, "File", "Save As…");
  const dialog = page.getByRole("dialog", { name: "Save project as" });
  await expect(dialog).toBeVisible();
  const field = dialog.getByRole("textbox", { name: "Project folder" });
  await expect(field).toBeFocused();
  await field.fill("/tmp/somewhere.vibe");

  // Tab and Shift+Tab cycle inside the dialog.
  for (let i = 0; i < 4; i += 1) {
    await page.keyboard.press("Tab");
    expect(await dialog.evaluate((element) => element.contains(document.activeElement))).toBe(true);
  }
  for (let i = 0; i < 4; i += 1) {
    await page.keyboard.press("Shift+Tab");
    expect(await dialog.evaluate((element) => element.contains(document.activeElement))).toBe(true);
  }

  // Focus moved to a control behind the modal comes back into the dialog.
  await page.getByRole("button", { name: "Add MIDI track" }).focus();
  expect(await dialog.evaluate((element) => element.contains(document.activeElement))).toBe(true);

  // With focus nowhere (page body), shortcuts do not reach the project.
  await page.evaluate(() => {
    if (document.activeElement instanceof HTMLElement) document.activeElement.blur();
  });
  await page.keyboard.press("Control+z");
  await page.keyboard.press("Delete");
  await page.waitForTimeout(300); // give a (wrong) edit.undo time to arrive
  expect(await trackList(agent)).toEqual(after);
  await expect(dialog).toBeVisible();
  expect(await dialog.evaluate((element) => element.contains(document.activeElement))).toBe(true);

  // Escape still cancels, and shortcuts work again once the dialog is gone.
  await page.evaluate(() => {
    if (document.activeElement instanceof HTMLElement) document.activeElement.blur();
  });
  await page.keyboard.press("Escape");
  await expect(dialog).toBeHidden();
  await page.keyboard.press("Control+z");
  await expect.poll(async () => trackList(agent)).toEqual([]);
});

test("T-034 review 6 Save As offers the suggested path, not text typed into an earlier dialog", async ({
  page,
  agent,
}) => {
  await openUi(page);
  const path = join(tempRoot, "Suggested.vibe");
  await agent.call("project.save", { path });
  await expect(page).toHaveTitle("Suggested — Vibe DAW");

  // Typed but cancelled text does not carry over to the next dialog.
  await chooseMenuItem(page, "File", "Save As…");
  const saveAs = page.getByRole("dialog", { name: "Save project as" });
  await expect(saveAs.getByRole("textbox", { name: "Project folder" })).toHaveValue(path);
  await saveAs.getByRole("textbox", { name: "Project folder" }).fill("/tmp/typed-and-cancelled.vibe");
  await saveAs.getByRole("button", { name: "Cancel" }).click();
  await expect(saveAs).toBeHidden();

  await chooseMenuItem(page, "File", "Save As…");
  await expect(saveAs.getByRole("textbox", { name: "Project folder" })).toHaveValue(path);
  await page.keyboard.press("Escape");
  await expect(saveAs).toBeHidden();
});

test("T-034 review Space on a focused File or Edit menu-bar button opens its menu and does not toggle playback", async ({
  page,
  agent,
}) => {
  await openUi(page);
  // An undo step, so the Edit menu has an enabled first item (Undo) that takes focus.
  await agent.call("track.create", { kind: "audio" });
  expect((await agent.call("transport.get", {})).playing).toBe(false);
  const bar = page.getByRole("navigation", { name: "Application menu" });
  for (const name of ["File", "Edit"] as const) {
    await bar.getByRole("button", { name }).focus();
    await page.keyboard.press("Space");
    const menu = page.getByRole("menu", { name });
    await expect(menu).toBeVisible();
    await expect(menu.getByRole("menuitem").first()).toBeFocused();
    await page.keyboard.press("Escape");
    await expect(menu).toBeHidden();
  }
  // Give a wrongly sent transport.play time to land before checking it was never sent.
  await page.waitForTimeout(300);
  expect((await agent.call("transport.get", {})).playing).toBe(false);

  // Space elsewhere still toggles playback.
  await page.evaluate(() => {
    if (document.activeElement instanceof HTMLElement) document.activeElement.blur();
  });
  await page.keyboard.press("Space");
  await expect.poll(async () => (await agent.call("transport.get", {})).playing).toBe(true);
  // Space toggles from the state the UI shows, so wait for it before stopping.
  await expect(page.getByRole("button", { name: "Play", exact: true })).toHaveAttribute(
    "aria-pressed",
    "true",
  );
  await page.keyboard.press("Space");
  await expect.poll(async () => (await agent.call("transport.get", {})).playing).toBe(false);
});
