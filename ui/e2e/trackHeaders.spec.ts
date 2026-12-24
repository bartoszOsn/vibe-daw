// T-029 track headers: add (menu, shortcuts), rename (double-click), delete (menu, Delete key), reorder
// (drag) — each checked against the engine's track.list — and RPC renames reaching the header.
import type { Page, WebSocketRoute } from "@playwright/test";
import type { EngineClient } from "../src/engine/rpcClient";
import { engineUrl, expect, openUi, test } from "./fixtures";

const rows = (page: Page) => page.getByRole("list", { name: "Tracks" }).getByRole("listitem");
// The row text also holds the mixer controls (T-055); names are compared on the name labels.
const rowNames = (page: Page) => rows(page).locator(".track-name");
const header = (page: Page, trackId: string) => page.getByTestId(`track-header-${trackId}`);

async function trackNames(agent: EngineClient): Promise<{ name: string; kind: string }[]> {
  return (await agent.call("track.list", {})).tracks.map(({ name, kind }) => ({ name, kind }));
}

async function createTracks(agent: EngineClient, names: readonly string[]): Promise<string[]> {
  const ids: string[] = [];
  for (const name of names) ids.push((await agent.call("track.create", { kind: "midi", name })).track.id);
  return ids;
}

test("T-029 AC1 add: context menu and Ctrl+Shift+T / Ctrl+T add tracks below the selection", async ({
  page,
  agent,
}) => {
  await openUi(page);

  // Menu on the empty part of the header column: appends (nothing selected).
  await page.getByRole("group", { name: "Add track" }).click({ button: "right", position: { x: 5, y: 5 } });
  const menu = page.getByRole("menu", { name: "Track" });
  await expect(menu.getByRole("menuitem")).toHaveText([/Insert MIDI track/, /Insert audio track/]);
  await menu.getByRole("menuitem", { name: /Insert MIDI track/ }).click();
  await expect(menu).toBeHidden();
  await expect.poll(() => trackNames(agent)).toEqual([{ name: "MIDI 1", kind: "midi" }]);
  // The new track is selected.
  await expect(rows(page).first()).toHaveAttribute("aria-current", "true");

  // Ctrl+T adds an audio track below the selected one, Ctrl+Shift+T a MIDI track.
  await page.keyboard.press("Control+t");
  await expect
    .poll(() => trackNames(agent))
    .toEqual([
      { name: "MIDI 1", kind: "midi" },
      { name: "Audio 1", kind: "audio" },
    ]);
  const [first] = (await agent.call("track.list", {})).tracks;
  if (first === undefined) throw new Error("track.list is empty");
  await header(page, first.id).click();
  await page.keyboard.press("Control+Shift+T");
  await expect
    .poll(() => trackNames(agent))
    .toEqual([
      { name: "MIDI 1", kind: "midi" },
      { name: "MIDI 2", kind: "midi" },
      { name: "Audio 1", kind: "audio" },
    ]);

  // Context menu on a track header inserts below that track.
  await header(page, first.id).click({ button: "right" });
  await page.getByRole("menuitem", { name: /Insert audio track/ }).click();
  await expect
    .poll(() => trackNames(agent))
    .toEqual([
      { name: "MIDI 1", kind: "midi" },
      { name: "Audio 2", kind: "audio" },
      { name: "MIDI 2", kind: "midi" },
      { name: "Audio 1", kind: "audio" },
    ]);
  await expect(rowNames(page)).toHaveText(["MIDI 1", "Audio 2", "MIDI 2", "Audio 1"]);
  // Each header shows its kind icon.
  await expect(header(page, first.id).getByRole("img", { name: "MIDI track" })).toBeVisible();
  await expect(rows(page).nth(1).getByRole("img", { name: "Audio track" })).toBeVisible();
});

test("T-029 AC1 rename: double-clicking a header renames the track", async ({ page, agent }) => {
  const [bassId, drumsId] = await createTracks(agent, ["Bass", "Drums"]);
  if (bassId === undefined || drumsId === undefined) throw new Error("tracks not created");
  await openUi(page);

  await header(page, bassId).dblclick();
  const input = page.getByRole("textbox", { name: "Rename Bass" });
  await expect(input).toBeFocused();
  await expect(input).toHaveValue("Bass");
  await input.fill("Sub Bass");
  await input.press("Enter");
  await expect(input).toBeHidden();
  await expect
    .poll(() => trackNames(agent))
    .toEqual([
      { name: "Sub Bass", kind: "midi" },
      { name: "Drums", kind: "midi" },
    ]);
  await expect(header(page, bassId)).toContainText("Sub Bass");
  await expect(header(page, bassId)).toBeFocused();

  // Escape cancels without a command; a blank name is ignored.
  await header(page, drumsId).dblclick();
  await page.getByRole("textbox", { name: "Rename Drums" }).fill("Not this");
  await page.getByRole("textbox", { name: "Rename Drums" }).press("Escape");
  await header(page, drumsId).dblclick();
  await page.getByRole("textbox", { name: "Rename Drums" }).fill("   ");
  await page.getByRole("textbox", { name: "Rename Drums" }).press("Enter");
  // The context menu's Rename (and F2) start the same inline editor; blur commits.
  await header(page, drumsId).click({ button: "right" });
  await page.getByRole("menuitem", { name: /Rename/ }).click();
  await page.getByRole("textbox", { name: "Rename Drums" }).fill("Break Drums");
  await page.getByRole("textbox", { name: "Rename Drums" }).blur();
  await expect
    .poll(() => trackNames(agent))
    .toEqual([
      { name: "Sub Bass", kind: "midi" },
      { name: "Break Drums", kind: "midi" },
    ]);
  // A single undo step per rename (the cancelled and blank attempts sent nothing).
  await agent.call("edit.undo", {});
  await agent.call("edit.undo", {});
  await expect
    .poll(() => trackNames(agent))
    .toEqual([
      { name: "Bass", kind: "midi" },
      { name: "Drums", kind: "midi" },
    ]);
});

test("T-029 AC1 delete: context menu Delete and the Delete key delete tracks", async ({ page, agent }) => {
  const [aId, bId, cId] = await createTracks(agent, ["Alpha", "Beta", "Gamma"]);
  if (aId === undefined || bId === undefined || cId === undefined) throw new Error("tracks not created");
  await openUi(page);

  await header(page, bId).click({ button: "right" });
  await page.getByRole("menuitem", { name: /Delete/ }).click();
  await expect
    .poll(() => trackNames(agent))
    .toEqual([
      { name: "Alpha", kind: "midi" },
      { name: "Gamma", kind: "midi" },
    ]);
  await expect(rowNames(page)).toHaveText(["Alpha", "Gamma"]);
  // The track that took its place is selected and focused, so Delete continues there.
  await expect(header(page, cId)).toBeFocused();
  await page.keyboard.press("Delete");
  await expect.poll(() => trackNames(agent)).toEqual([{ name: "Alpha", kind: "midi" }]);

  await header(page, aId).click();
  await page.keyboard.press("Delete");
  await expect.poll(() => trackNames(agent)).toEqual([]);
  await expect(rows(page)).toHaveCount(0);
});

test("T-029 AC1 reorder: dragging a header moves the track", async ({ page, agent }) => {
  const [aId, , , dId] = await createTracks(agent, ["One", "Two", "Three", "Four"]);
  if (aId === undefined || dId === undefined) throw new Error("tracks not created");
  await openUi(page);
  const names = async (): Promise<string[]> => (await trackNames(agent)).map(({ name }) => name);

  // Drag "One" down below "Three".
  const from = await header(page, aId).boundingBox();
  const three = await rows(page).nth(2).boundingBox();
  if (from === null || three === null) throw new Error("no layout");
  await page.mouse.move(from.x + 40, from.y + from.height / 2);
  await page.mouse.down();
  await page.mouse.move(from.x + 40, three.y + three.height * 0.75, { steps: 8 });
  // Drop marker in the gap between "Three" and "Four".
  await expect(rows(page).nth(3)).toHaveAttribute("data-drop", "before");
  await expect(rows(page).first()).toHaveAttribute("data-drag-source", "true");
  await page.mouse.up();
  await expect.poll(names).toEqual(["Two", "Three", "One", "Four"]);
  await expect(rowNames(page)).toHaveText(["Two", "Three", "One", "Four"]);
  await expect(page.locator("[data-drop]")).toHaveCount(0);

  // Drag "Four" up to the top.
  const four = await header(page, dId).boundingBox();
  const top = await rows(page).first().boundingBox();
  if (four === null || top === null) throw new Error("no layout");
  await page.mouse.move(four.x + 40, four.y + four.height / 2);
  await page.mouse.down();
  await page.mouse.move(four.x + 40, top.y + 2, { steps: 8 });
  await page.mouse.up();
  await expect.poll(names).toEqual(["Four", "Two", "Three", "One"]);

  // A click without movement does not move anything; Alt+Up/Down move the focused track by one.
  await header(page, dId).click();
  await page.keyboard.press("Alt+ArrowDown");
  await expect.poll(names).toEqual(["Two", "Four", "Three", "One"]);
  await expect(header(page, dId)).toBeFocused();
});

test("T-029 AC2 a track renamed via RPC updates the header within 500 ms", async ({ page, agent }) => {
  const [trackId] = await createTracks(agent, ["Pad"]);
  if (trackId === undefined) throw new Error("track not created");
  await openUi(page);
  await expect(header(page, trackId)).toContainText("Pad");

  const started = performance.now();
  await agent.call("track.rename", { trackId, name: "Agent Pad" });
  await expect(header(page, trackId)).toContainText("Agent Pad", { timeout: 500 });
  const elapsedMs = performance.now() - started;
  test.info().annotations.push({ type: "AC2 latency", description: `${elapsedMs.toFixed(1)} ms` });
  console.log(`T-029 AC2: header renamed ${elapsedMs.toFixed(1)} ms after track.rename was sent`);
  expect(elapsedMs).toBeLessThan(500);
  await expect(rowNames(page)).toHaveText(["Agent Pad"]);
});

test("T-048 a return track created via RPC shows its header with the return icon and mixer controls", async ({
  page,
  agent,
}) => {
  const [bassId] = await createTracks(agent, ["Bass"]);
  if (bassId === undefined) throw new Error("track not created");
  const { track } = await agent.call("track.create", { kind: "return", name: "Reverb" });
  await agent.call("send.add", { trackId: bassId, returnTrackId: track.id, levelDb: -6 });
  await openUi(page);

  await expect(rowNames(page)).toHaveText(["Bass", "Reverb"]);
  const row = rows(page).nth(1);
  await expect(row).toHaveAttribute("data-track-kind", "return");
  await expect(header(page, track.id).getByRole("img", { name: "Return track" })).toBeVisible();
  // The mixer controls work on a return track like on any track.
  await page.getByRole("button", { name: "Mute Reverb" }).click();
  await expect.poll(async () => (await agent.call("project.get", {})).tracks[1]?.muted).toBe(true);
});

/** What of a track command's outcome reaches the UI late: its reply, or the project.changed event. */
type Late = "reply" | "event";

/**
 * Holds back the replies to the UI's `method` requests, or the project.changed events, from hold() to
 * release(). Must be called before openUi.
 */
async function lateMessages(page: Page, method: string, late: Late) {
  let holding = false;
  const held: { ws: WebSocketRoute; message: string | Buffer }[] = [];
  const ids = new Set<unknown>();
  const parse = (message: string | Buffer): Record<string, unknown> | null =>
    typeof message === "string" ? (JSON.parse(message) as Record<string, unknown>) : null;
  await page.routeWebSocket(engineUrl(), (ws) => {
    const server = ws.connectToServer();
    ws.onMessage((message) => {
      const request = parse(message);
      if (request?.["method"] === method) ids.add(request["id"]);
      server.send(message);
    });
    server.onMessage((message) => {
      const answer = parse(message);
      const matches =
        answer !== null &&
        (late === "event" ? answer["method"] === "project.changed" : ids.has(answer["id"]));
      if (holding && matches) held.push({ ws, message });
      else ws.send(message);
    });
  });
  return {
    hold: (): void => {
      holding = true;
    },
    heldCount: (): number => held.length,
    /** Delivers what was held, in order, and gives the UI time to (wrongly) react to it. */
    release: async (): Promise<void> => {
      holding = false;
      for (const { ws, message } of held.splice(0)) ws.send(message);
      await page.waitForTimeout(200);
    },
  };
}

for (const late of ["reply", "event"] as const) {
  test(`T-201 AC1 the track moved last with Alt+Arrow keeps the focus when the ${late} comes late`, async ({
    page,
    agent,
  }) => {
    const [aId, , , dId, eId] = await createTracks(agent, ["A", "B", "C", "D", "E"]);
    if (aId === undefined || dId === undefined || eId === undefined) throw new Error("tracks not created");
    const { group } = await agent.call("track.group", { trackIds: [aId], name: "G" }); // G A B C D E
    const messages = await lateMessages(page, "track.move", late);
    await openUi(page);
    const names = async (): Promise<string[]> => (await trackNames(agent)).map(({ name }) => name);

    // The user moves a group and goes on to a track; only then the rest of the group's move arrives. The
    // focus stays on the track, so the next key press moves the track and not the group again.
    messages.hold();
    await header(page, group.id).focus();
    await page.keyboard.press("Alt+ArrowDown");
    await expect.poll(names).toEqual(["B", "G", "A", "C", "D", "E"]);
    await expect(header(page, group.id)).toBeFocused();
    await header(page, eId).focus();
    await expect.poll(messages.heldCount).toBe(1);
    await messages.release();
    await expect(rowNames(page)).toHaveText(["B", "G", "A", "C", "D", "E"]);
    await page.keyboard.press("Alt+ArrowUp");
    await expect(header(page, eId)).toBeFocused();
    await expect(header(page, eId)).toHaveAttribute("data-selected", "true");
    await expect.poll(names).toEqual(["B", "G", "A", "C", "E", "D"]);
    await expect(rowNames(page)).toHaveText(["B", "G", "A", "C", "E", "D"]);

    // Several quick presses, without waiting for anything; the next press still moves the same track. Only the
    // focus is checked here: a press before the last move has arrived can get lost, so the number of places
    // moved is not asserted. The lost presses belong to T-204.
    messages.hold();
    for (let press = 0; press < 3; press++) await page.keyboard.press("Alt+ArrowUp");
    await expect.poll(messages.heldCount).toBeGreaterThan(0);
    await messages.release();
    await expect(header(page, eId)).toBeFocused();
    const before = await names();
    await expect(rowNames(page)).toHaveText(before);
    await page.keyboard.press("Alt+ArrowDown");
    await expect.poll(async () => (await names()).indexOf("E")).toBeGreaterThan(before.indexOf("E"));
    await expect(header(page, eId)).toBeFocused();
  });

  for (const { method, key } of [
    { method: "track.move", key: "Alt+ArrowUp" },
    { method: "track.delete", key: "Delete" },
  ]) {
    test(`T-201 AC2 ${method} does not take the focus from another element when the ${late} comes late`, async ({
      page,
      agent,
    }) => {
      const [, bId] = await createTracks(agent, ["A", "B", "C"]);
      if (bId === undefined) throw new Error("tracks not created");
      const messages = await lateMessages(page, method, late);
      await openUi(page);
      await header(page, bId).focus();
      messages.hold();
      await page.keyboard.press(key);
      const tempo = page.getByRole("group", { name: "Transport" }).getByLabel("Tempo");
      await tempo.focus();
      await expect.poll(messages.heldCount).toBe(1);
      await messages.release();
      await expect(rowNames(page)).toHaveText(method === "track.move" ? ["B", "A", "C"] : ["A", "C"]);
      await expect(tempo).toBeFocused();
    });
  }

  test(`T-201 Delete focuses the next track when the ${late} comes late`, async ({ page, agent }) => {
    const [, bId, cId] = await createTracks(agent, ["A", "B", "C"]);
    if (bId === undefined || cId === undefined) throw new Error("tracks not created");
    const messages = await lateMessages(page, "track.delete", late);
    await openUi(page);
    await header(page, bId).focus();
    messages.hold();
    await page.keyboard.press("Delete");
    await expect.poll(messages.heldCount).toBe(1);
    await messages.release();
    await expect(rowNames(page)).toHaveText(["A", "C"]);
    await expect(header(page, cId)).toBeFocused();
  });

  test(`T-201 deleting a group focuses the next track, also from a track inside it, when the ${late} comes late`, async ({
    page,
    agent,
  }) => {
    const [, bId, cId, dId] = await createTracks(agent, ["A", "B", "C", "D"]);
    if (bId === undefined || cId === undefined || dId === undefined) throw new Error("tracks not created");
    const { group } = await agent.call("track.group", { trackIds: [bId, cId], name: "G" }); // A G B C D
    const messages = await lateMessages(page, "track.delete", late);
    await openUi(page);
    await expect(rowNames(page)).toHaveText(["A", "G", "B", "C", "D"]);
    messages.hold();
    // In one go: the user reaches the track inside the group before the engine's answer does.
    await header(page, group.id).focus();
    await header(page, group.id).evaluate((element, childTestId) => {
      element.dispatchEvent(new KeyboardEvent("keydown", { key: "Delete", bubbles: true, cancelable: true }));
      const child = document.querySelector<HTMLElement>(`[data-testid="${childTestId}"]`);
      child?.focus();
      child?.click();
    }, `track-header-${cId}`);
    await expect.poll(messages.heldCount).toBe(1);
    await messages.release();
    await expect(rowNames(page)).toHaveText(["A", "D"]);
    await expect(header(page, dId)).toBeFocused();
    await expect(header(page, dId)).toHaveAttribute("data-selected", "true");
  });
}

test("T-201 AC2 ending a rename with a click on another element leaves the focus there", async ({
  page,
  agent,
}) => {
  const [aId] = await createTracks(agent, ["A"]);
  if (aId === undefined) throw new Error("track not created");
  await openUi(page);
  await header(page, aId).dblclick();
  await page.getByRole("textbox", { name: "Rename A" }).fill("B");
  const tempo = page.getByRole("group", { name: "Transport" }).getByLabel("Tempo");
  await tempo.click();
  await expect(rowNames(page)).toHaveText(["B"]);
  await page.waitForTimeout(200);
  await expect(tempo).toBeFocused();
});
