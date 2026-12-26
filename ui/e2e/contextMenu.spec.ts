// T-157: the app's own menus instead of the browser's.
//  - AC1: right-clicks all over the app never open the browser's menu; clips and notes are selected by them.
//  - AC3: menus with the keyboard, incl. submenus (on a page of its own, menuPage/), and the menu of text fields.
import { mkdtempSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import type { Locator, Page } from "@playwright/test";
import { createServer, type ViteDevServer } from "vite";
import { expect, openUi, test } from "./fixtures";
import { arrangementClip, openClipWithNotes, pianoNote } from "./pianoRollHelpers";

const uiDir = resolve(dirname(fileURLToPath(import.meta.url)), "..");

declare global {
  interface Window {
    /** For every `contextmenu` event so far: whether the browser's menu was prevented. */
    __menuEvents: boolean[];
  }
}

/** Records every `contextmenu` event of the page; call before it loads. */
async function watchMenuEvents(page: Page): Promise<void> {
  await page.addInitScript(() => {
    window.__menuEvents = [];
    // Before all other listeners; the result is read when they have all run.
    window.addEventListener(
      "contextmenu",
      (event) => setTimeout(() => window.__menuEvents.push(event.defaultPrevented)),
      true,
    );
  });
}

/** What the page gets when the user goes to another window; a headless browser has only one. */
async function switchWindow(page: Page): Promise<void> {
  await page.evaluate(() => window.dispatchEvent(new Event("blur")));
}

/** Right-clicks a grid of points over the whole window. Each shows one of our menus or nothing. */
async function rightClickEverywhere(page: Page, view: string): Promise<void> {
  const { width, height } = page.viewportSize() ?? { width: 0, height: 0 };
  const menus = new Set<string>();
  await page.evaluate(() => (window.__menuEvents = []));
  let clicks = 0;
  for (let y = 8; y < height; y += 44) {
    for (let x = 12; x < width; x += 84) {
      await page.mouse.click(x, y, { button: "right" });
      clicks += 1;
      for (const menu of await page.getByRole("menu").all())
        menus.add((await menu.getAttribute("aria-label")) ?? "");
      if ((await page.getByRole("menu").count()) > 0) await page.keyboard.press("Escape");
      await expect(page.getByRole("menu")).toHaveCount(0);
    }
  }
  await expect.poll(() => page.evaluate(() => window.__menuEvents.length), view).toBe(clicks);
  const events = await page.evaluate(() => window.__menuEvents);
  expect(
    events.filter((prevented) => !prevented),
    view,
  ).toEqual([]);
  expect(
    [...menus].filter((name) => !["Track", "Text"].includes(name)),
    view,
  ).toEqual([]);
}

test("T-157 AC1 a right-click anywhere shows our menu or nothing", async ({ page, agent }) => {
  test.setTimeout(180_000);
  await watchMenuEvents(page);
  await agent.call("track.create", { kind: "audio", name: "Voice" });
  await agent.call("track.create", { kind: "return", name: "Room" });
  const { clipId } = await openClipWithNotes(page, agent, [
    { pitch: 72, start: 0, length: 4, velocity: 100 },
  ]);
  await rightClickEverywhere(page, "piano roll");

  const { tracks } = await agent.call("project.get", {});
  const keys = tracks.find((track) => track.clips.some((clip) => clip.id === clipId));
  if (keys === undefined) throw new Error("no track with the clip");
  await agent.call("device.addInstrument", { trackId: keys.id, pluginId: "synth" });
  await agent.call("device.addEffect", { trackId: keys.id, pluginId: "eq" });
  await page.getByTestId(`track-header-${keys.id}`).click({ position: { x: 5, y: 5 } });
  await expect(page.getByRole("region", { name: "Keys devices" })).toBeVisible();
  await rightClickEverywhere(page, "devices");

  await page.getByRole("tab", { name: "Mixer" }).click();
  await expect(page.getByRole("region", { name: "Mixer" })).toBeVisible();
  await rightClickEverywhere(page, "mixer");

  const bar = page.getByRole("navigation", { name: "Application menu" });
  await bar.getByRole("button", { name: "Options" }).click();
  await page.getByRole("menuitem", { name: /Preferences/ }).click();
  await expect(page.getByRole("dialog", { name: "Preferences" })).toBeVisible();
  const dialogBox = await page.getByRole("dialog").boundingBox();
  if (dialogBox === null) throw new Error("the dialog has no box");
  await page.evaluate(() => (window.__menuEvents = []));
  for (const at of [0.1, 0.3, 0.5, 0.7, 0.9])
    await page.mouse.click(dialogBox.x + dialogBox.width / 2, dialogBox.y + dialogBox.height * at, {
      button: "right",
    });
  await expect.poll(() => page.evaluate(() => window.__menuEvents)).toEqual([true, true, true, true, true]);
  await page.keyboard.press("Escape");

  // On a menu itself.
  await bar.getByRole("button", { name: "File" }).click();
  await page.evaluate(() => (window.__menuEvents = []));
  await page.getByRole("menuitem", { name: "New" }).click({ button: "right" });
  await expect.poll(() => page.evaluate(() => window.__menuEvents)).toEqual([true]);
  await expect(page.getByRole("menu", { name: "File" })).toBeVisible();
});

test("T-157 a right-click selects the clip or note under the mouse unless it is in the selection", async ({
  page,
  agent,
}) => {
  const { clipId, noteIds } = await openClipWithNotes(page, agent, [
    { pitch: 72, start: 0, length: 1, velocity: 100 },
    { pitch: 74, start: 2, length: 1, velocity: 100 },
    { pitch: 76, start: 4, length: 1, velocity: 100 },
  ]);
  const { tracks } = await agent.call("project.get", {});
  const trackId = tracks.find((track) => track.clips.length > 0)?.id ?? "";
  const { clip: second } = await agent.call("clip.createMidi", { trackId, start: 8, length: 4 });
  const { clip: third } = await agent.call("clip.createMidi", { trackId, start: 12, length: 4 });

  const check = async (items: readonly Locator[]): Promise<void> => {
    const [a, b, c] = items;
    if (a === undefined || b === undefined || c === undefined) throw new Error("three items expected");
    const selected = () =>
      Promise.all(items.map(async (item) => (await item.getAttribute("data-selected")) === "true"));
    await a.click();
    await b.click({ button: "right" });
    await expect.poll(selected).toEqual([false, true, false]);
    await a.click({ modifiers: ["Shift"] });
    await expect.poll(selected).toEqual([true, true, false]);
    await a.click({ button: "right" });
    await expect.poll(selected).toEqual([true, true, false]);
    await c.click({ button: "right" });
    await expect.poll(selected).toEqual([false, false, true]);
  };
  await check(noteIds.map((id) => pianoNote(page, id)));
  await check([clipId, second.id, third.id].map((id) => arrangementClip(page, id)));
});

test("T-157 AC3 the app's shortcuts do nothing while a menu is open", async ({ page, agent }) => {
  const { track } = await agent.call("track.create", { kind: "midi", name: "Bass" });
  await openUi(page);
  const header = page.getByTestId(`track-header-${track.id}`);
  await header.focus();
  await page.keyboard.press("Shift+F10");
  const menu = page.getByRole("menu", { name: "Track" });
  await expect(menu.getByRole("menuitem").first()).toBeFocused();
  for (const key of ["F9", "Delete", "Control+t", "Control+d", "p"]) await page.keyboard.press(key);
  await expect(menu).toBeVisible();
  // Space chooses the item, "Insert MIDI track", and does not start playback.
  await page.keyboard.press("Space");
  await expect(menu).toBeHidden();
  await expect(page.locator(".track-header")).toHaveCount(2);

  // Also in a menu that leaves the focus in its field.
  await page.getByLabel("Tempo").click({ button: "right" });
  await expect(page.getByRole("menu", { name: "Text" })).toBeVisible();
  for (const key of ["F9", "Delete", "7", "Control+z"]) await page.keyboard.press(key);
  await page.keyboard.press("Escape");
  await expect(page.getByRole("menu")).toHaveCount(0);
  await expect(page.getByLabel("Tempo")).toHaveValue(/^120/);

  await page.waitForTimeout(300); // time for a wrongly sent command
  const state = await agent.call("transport.get", {});
  expect([state.playing, state.recording.active]).toEqual([false, false]);
  expect((await agent.call("project.get", {})).tracks.map((each) => each.name)).toContain("Bass");
});

test("T-157 closing a menu gives the focus back, except by a click elsewhere", async ({ page, agent }) => {
  const { track } = await agent.call("track.create", { kind: "midi", name: "Bass" });
  await openUi(page);
  const header = page.getByTestId(`track-header-${track.id}`);
  const file = page
    .getByRole("navigation", { name: "Application menu" })
    .getByRole("button", { name: "File" });
  const search = page.getByRole("searchbox");
  for (const [owner, key] of [
    [header, "Shift+F10"],
    [file, "Enter"],
  ] as const) {
    const open = async (): Promise<void> => {
      await owner.focus();
      await page.keyboard.press(key);
      await expect(page.getByRole("menuitem").first()).toBeFocused();
    };
    await open();
    await page.keyboard.press("Tab");
    await expect(page.getByRole("menu")).toHaveCount(0);
    await expect(owner).toBeFocused();
    await open();
    await switchWindow(page);
    await expect(page.getByRole("menu")).toHaveCount(0);
    await expect(owner).toBeFocused();
    await open();
    await search.click();
    await expect(page.getByRole("menu")).toHaveCount(0);
    await expect(search).toBeFocused();
  }
});

/** Opens the text menu of `field` with the mouse and chooses `item`. */
async function chooseInField(page: Page, field: Locator, item: string): Promise<void> {
  await field.click({ button: "right" });
  await page.getByRole("menu", { name: "Text" }).getByRole("menuitem", { name: item }).click();
  await expect(page.getByRole("menu")).toHaveCount(0);
}

test("T-157 AC3 text fields have a menu with Cut, Copy, Paste and Select All", async ({
  page,
  agent,
  context,
}) => {
  await context.grantPermissions(["clipboard-read", "clipboard-write"]);
  const clipboard = () => page.evaluate(() => navigator.clipboard.readText());
  const { track } = await agent.call("track.create", { kind: "midi", name: "Bass line" });
  await openUi(page);

  // The name field closes when it loses the focus, and its header has a menu of its own.
  await page.getByTestId(`track-header-${track.id}`).focus();
  await page.keyboard.press("F2");
  const name = page.getByRole("textbox", { name: "Rename Bass line" });
  await expect(name).toBeFocused();
  await chooseInField(page, name, "Select All");
  await name.click({ button: "right" });
  const menu = page.getByRole("menu", { name: "Text" });
  await expect(menu.getByRole("menuitem")).toHaveText([/Cut/, /Copy/, /Paste/, /Select All/]);
  await expect(page.getByRole("menu")).toHaveCount(1);
  await page.screenshot({ path: "test-results/T-157-text-menu.png" });

  // With the keyboard; the field keeps the focus and its selection.
  await expect(name).toBeFocused();
  await expect(menu.getByRole("menuitem", { name: "Cut" })).toHaveAttribute("data-active", "true");
  await page.keyboard.press("ArrowDown");
  await page.keyboard.press("Enter");
  await expect(menu).toBeHidden();
  expect(await clipboard()).toBe("Bass line");
  await expect(name).toHaveValue("Bass line");

  await chooseInField(page, name, "Cut");
  await expect(name).toHaveValue("");
  await name.click({ button: "right" });
  for (const item of ["Cut", "Copy", "Select All"])
    await expect(menu.getByRole("menuitem", { name: item })).toBeDisabled();
  await page.keyboard.press("Enter"); // Paste is the only one left
  await expect(name).toHaveValue("Bass line");
  // At the cursor, on one line, and one step for the field's own undo.
  await page.evaluate(() => navigator.clipboard.writeText(" two\nthree"));
  await chooseInField(page, name, "Paste");
  await expect(name).toHaveValue(/ two three/);
  await page.keyboard.press("Control+z");
  await expect(name).toHaveValue("Bass line");
  await page.keyboard.press("End");
  await chooseInField(page, name, "Paste");
  await expect(name).toHaveValue(/ two three/); // the clipboard is read asynchronously
  await page.keyboard.press("Enter");
  await expect.poll(async () => (await agent.call("project.get", {})).tracks[0]?.name).toMatch(/two three/);
});

test("T-157 AC3 the text menu works in a dialog and in number fields", async ({ page, agent, context }) => {
  await context.grantPermissions(["clipboard-read", "clipboard-write"]);
  await agent.call("track.create", { kind: "midi" });
  await openUi(page);
  await page.getByRole("button", { name: "Add MIDI track" }).focus();
  await page.keyboard.press("Control+Shift+R");
  const dialog = page.getByRole("dialog", { name: /Export/ });
  await dialog.getByText("Custom", { exact: false }).first().click();
  const end = dialog.getByLabel("End (beats)");
  await end.fill("12.5");
  await chooseInField(page, end, "Select All");
  await chooseInField(page, end, "Cut");
  await expect(end).toHaveValue("");
  await chooseInField(page, end, "Paste");
  await expect(end).toHaveValue("12.5");
  // Escape closes the menu, not the dialog.
  await end.click({ button: "right" });
  await page.keyboard.press("Escape");
  await expect(page.getByRole("menu")).toHaveCount(0);
  await expect(dialog).toBeVisible();
  await expect(end).toBeFocused();
});

test("T-157 AC3 Paste takes the text from the desktop app, and says when a browser refuses", async ({
  page,
  agent,
}) => {
  await agent.call("track.create", { kind: "midi" });
  await openUi(page); // no permission for the clipboard
  const search = page.getByRole("searchbox");
  await page.evaluate(() => {
    navigator.clipboard.readText = () => Promise.reject(new Error("denied"));
  });
  await chooseInField(page, search, "Paste");
  await expect(page.getByRole("alert")).toContainText("clipboard cannot be read");

  await page.evaluate(() => {
    const reject = (): Promise<never> => Promise.reject(new Error("not used"));
    window.vibeNative = {
      version: 1,
      ping: reject,
      chooseAudioFile: reject,
      chooseProjectToOpen: reject,
      chooseProjectSaveLocation: reject,
      onFilesDropped: () => () => {},
      readClipboardText: () => Promise.resolve("reverb żółw"),
    };
  });
  await chooseInField(page, search, "Paste");
  await expect(search).toHaveValue("reverb żółw");
});

test.describe("menu page", () => {
  let server: ViteDevServer;
  let cacheDir = "";
  let url = "";
  test.beforeAll(async () => {
    cacheDir = mkdtempSync(join(tmpdir(), "vibe-e2e-t157-"));
    server = await createServer({
      root: uiDir,
      configFile: resolve(uiDir, "vite.config.ts"),
      cacheDir,
      logLevel: "error",
      server: { host: "127.0.0.1", port: 0, hmr: false },
      optimizeDeps: { entries: ["e2e/menuPage/index.html"] },
    });
    await server.listen();
    url = `${server.resolvedUrls?.local[0] ?? ""}e2e/menuPage/index.html`;
  });
  test.afterAll(async () => {
    await server.close();
    rmSync(cacheDir, { recursive: true, force: true });
  });

  const log = (page: Page) => page.getByLabel("Log");
  const item = (page: Page, name: string) => page.getByRole("menuitem", { name });

  test("T-157 AC3 keyboard: submenus, check marks and the color row", async ({ page }) => {
    await page.goto(url);
    const one = page.getByRole("button", { name: "one" });
    const press = async (...keys: string[]): Promise<void> => {
      for (const key of keys) await page.keyboard.press(key);
    };
    await one.focus();
    await press("Shift+F10");
    await expect(item(page, "Cut")).toBeFocused();
    await expect(page.getByRole("separator")).toHaveCount(1);

    // Down passes the disabled item and the separator.
    await press("ArrowDown");
    const loop = page.getByRole("menuitemcheckbox", { name: "Loop" });
    await expect(loop).toBeFocused();
    await expect(loop).toHaveAttribute("aria-checked", "true");
    await press("ArrowDown");
    await expect(item(page, "Insert")).toBeFocused();
    await expect(item(page, "Insert")).toHaveAttribute("aria-expanded", "false");
    await press("ArrowRight");
    await expect(item(page, "Insert")).toHaveAttribute("aria-expanded", "true");
    await expect(item(page, "MIDI")).toBeFocused();
    await press("ArrowDown", "Enter");
    await expect(item(page, "Deep")).toBeFocused();
    await press("ArrowLeft");
    await expect(item(page, "Deep")).toHaveCount(0);
    await expect(item(page, "More")).toBeFocused();
    await press("ArrowRight", "Escape", "Escape");
    await expect(item(page, "Insert")).toBeFocused();
    await expect(page.getByRole("menu")).toHaveCount(1);
    await press("ArrowRight", "ArrowDown", "ArrowRight", "Enter");
    await expect(page.getByRole("menu")).toHaveCount(0);
    await expect(log(page)).toContainText("insert deep");
    await expect(one).toBeFocused();

    // The color row starts at the current color.
    await press("Shift+F10", "End", "ArrowUp");
    await expect(page.getByRole("menuitemradio", { name: "Green" })).toBeFocused();
    await expect(page.getByRole("menuitemradio", { name: "Green" })).toHaveAttribute("aria-checked", "true");
    await press("ArrowRight", "ArrowRight");
    await expect(page.getByRole("menuitemradio", { name: "Blue" })).toBeFocused();
    await page.screenshot({ path: "test-results/T-157-menu-page.png" });
    await press("Enter");
    await expect(log(page)).toContainText("color #0000FF");
    await press("Shift+F10", "ArrowDown", "Space");
    await expect(log(page)).toContainText("looped false");
    await press("Shift+F10", "ArrowDown");
    await expect(loop).toHaveAttribute("aria-checked", "false");
    await press("Escape");
    await expect(page.getByRole("menu")).toHaveCount(0);
    await expect(one).toBeFocused();

    // Tab, also in a submenu, and another window close it all and give the focus back; a click elsewhere does not.
    await press("Shift+F10", "ArrowDown", "ArrowDown", "ArrowRight");
    await expect(item(page, "MIDI")).toBeFocused();
    await press("Tab");
    await expect(page.getByRole("menu")).toHaveCount(0);
    await expect(one).toBeFocused();
    await press("Shift+F10");
    await expect(item(page, "Cut")).toBeFocused();
    await switchWindow(page);
    await expect(page.getByRole("menu")).toHaveCount(0);
    await expect(one).toBeFocused();
    await press("Shift+F10");
    await expect(item(page, "Cut")).toBeFocused();
    await page.getByRole("button", { name: "two" }).click();
    await expect(page.getByRole("menu")).toHaveCount(0);
    await expect(page.getByRole("button", { name: "two" })).toBeFocused();
  });

  test("T-157 mouse: submenus open beside their item, inside the window", async ({ page }) => {
    await page.goto(url);
    await page.getByRole("button", { name: "two" }).click({ button: "right" });
    await item(page, "Insert").hover();
    const submenu = page.getByRole("menu", { name: "Insert" });
    await expect(submenu).toBeVisible();
    await item(page, "More").hover();
    await expect(item(page, "Deep")).toBeVisible();
    await page.screenshot({ path: "test-results/T-157-submenus.png" });
    const width = page.viewportSize()?.width ?? 0;
    for (const menu of await page.getByRole("menu").all()) {
      const box = await menu.boundingBox();
      expect(box?.x).toBeGreaterThanOrEqual(0);
      expect((box?.x ?? 0) + (box?.width ?? 0)).toBeLessThanOrEqual(width);
    }
    const [parent, child] = [
      await page.getByRole("menu", { name: "Things" }).boundingBox(),
      await submenu.boundingBox(),
    ];
    expect(child?.x ?? 0).toBeLessThan(parent?.x ?? 0);
    // Resting on another item closes them.
    await item(page, "Cut").hover();
    await expect(submenu).toBeHidden();
    await item(page, "Insert").click();
    await item(page, "MIDI").click();
    await expect(log(page)).toContainText("insert MIDI");
    await page.getByRole("button", { name: "one" }).click({ button: "right" });
    await item(page, "Delete").click();
    await expect(log(page)).toContainText("delete one");
  });
});
