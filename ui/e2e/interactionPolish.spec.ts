// T-095: transport and track header interaction polish (follow-ups from the T-029 and T-032 reviews).
// Alt+drag moves the loop, Space activates a focused menu item, holding Ctrl+T adds one track, the Loop
// button toggles from the newest engine state, and the T-029 minors (stale focus request, drop index
// after the list changed, menu focus with every item disabled, rename state after a disconnect). Every
// result is read from the engine through a separate RPC client (the "agent").
import type { Locator, Page, WebSocketRoute } from "@playwright/test";
import type { EngineClient } from "../src/engine/rpcClient";
import { engineUrl, expect, openUi, test } from "./fixtures";

interface Box {
  x: number;
  y: number;
  width: number;
  height: number;
}

async function boxOf(locator: Locator): Promise<Box> {
  const box = await locator.boundingBox();
  if (box === null) throw new Error("element has no bounding box (not rendered)");
  return box;
}

const transportGroup = (page: Page): Locator => page.getByRole("group", { name: "Transport" });
const rulerBar = (page: Page, bar: number): Locator => page.getByTestId(`ruler-bar-${String(bar)}`);
const rows = (page: Page): Locator => page.getByRole("list", { name: "Tracks" }).getByRole("listitem");
const header = (page: Page, trackId: string): Locator => page.getByTestId(`track-header-${trackId}`);
const connection = (page: Page): Locator => page.getByRole("status", { name: "Engine connection" });

async function trackNames(agent: EngineClient): Promise<string[]> {
  return (await agent.call("track.list", {})).tracks.map(({ name }) => name);
}

async function createTracks(agent: EngineClient, names: readonly string[]): Promise<string[]> {
  const ids: string[] = [];
  for (const name of names) ids.push((await agent.call("track.create", { kind: "midi", name })).track.id);
  return ids;
}

function parse(message: string | Buffer): Record<string, unknown> | null {
  if (typeof message !== "string") return null;
  return JSON.parse(message) as Record<string, unknown>;
}

/**
 * Routes the UI's engine connection through Playwright so a test can cut it: while offline every socket
 * (and every reconnect attempt) is closed at once. Must be called before openUi.
 */
async function controllableConnection(page: Page): Promise<{ setOffline(offline: boolean): void }> {
  let offline = false;
  const open = new Map<WebSocketRoute, WebSocketRoute>();
  await page.routeWebSocket(engineUrl(), (ws) => {
    if (offline) {
      void ws.close();
      return;
    }
    const server = ws.connectToServer();
    open.set(ws, server);
    ws.onClose(() => {
      open.delete(ws);
      void server.close();
    });
  });
  return {
    setOffline: (next) => {
      offline = next;
      if (!next) return;
      for (const [ws, server] of open) {
        void ws.close();
        void server.close();
      }
      open.clear();
    },
  };
}

test.afterEach(async ({ agent }) => {
  await agent.call("transport.stop", {});
});

test("T-095 AC1 Alt+dragging the loop brace from bar 1 to bar 2 moves a 0-16 loop to 4-20", async ({
  page,
  agent,
}) => {
  await openUi(page);
  const brace = page.getByTestId("loop-brace");
  // New project: loop 0-16 beats (ADR-030).
  await expect(brace).toHaveAttribute("data-start", "0");
  await expect(brace).toHaveAttribute("data-length", "16");
  const braceBox = await boxOf(brace);
  const bar1 = await boxOf(rulerBar(page, 1));
  const bar2 = await boxOf(rulerBar(page, 2));
  const y = braceBox.y + braceBox.height / 2;

  await page.keyboard.down("Alt");
  await page.mouse.move(bar1.x + 2, y);
  await page.mouse.down();
  await page.mouse.move((bar1.x + bar2.x) / 2, y, { steps: 4 });
  await page.mouse.move(bar2.x + 2, y, { steps: 4 });
  // The preview keeps the length and moves the start.
  await expect(brace).toHaveAttribute("data-start", "4");
  await expect(brace).toHaveAttribute("data-length", "16");
  await page.mouse.up();
  await page.keyboard.up("Alt");

  await expect
    .poll(async () => (await agent.call("transport.get", {})).loop)
    .toEqual({ enabled: false, start: 4, length: 16 });
  await expect(brace).toHaveAttribute("data-start", "4");
  expect(Math.abs((await boxOf(brace)).x - bar2.x)).toBeLessThanOrEqual(1);
  // One transport.setLoop: a single undo brings back 0-16.
  await agent.call("edit.undo", {});
  await expect
    .poll(async () => (await agent.call("transport.get", {})).loop)
    .toEqual({ enabled: false, start: 0, length: 16 });
  await expect(brace).toHaveAttribute("data-start", "0");

  // Without Alt, the same drag on the brace body draws a new range (T-032 AC3 behaviour).
  await page.mouse.move(bar1.x + 2, y);
  await page.mouse.down();
  await page.mouse.move(bar2.x + 2, y, { steps: 6 });
  await page.mouse.up();
  await expect
    .poll(async () => (await agent.call("transport.get", {})).loop)
    .toEqual({ enabled: false, start: 0, length: 4 });
});

test("T-095 AC2 Space on a focused track context menu item activates it and does not start playback", async ({
  page,
  agent,
}) => {
  const [bassId] = await createTracks(agent, ["Bass"]);
  if (bassId === undefined) throw new Error("track not created");
  await openUi(page);

  await header(page, bassId).click({ button: "right" });
  const menu = page.getByRole("menu", { name: "Track" });
  const insertMidi = menu.getByRole("menuitem", { name: /Insert MIDI track/ });
  await expect(insertMidi).toBeFocused();
  await page.keyboard.press("Space");

  await expect(menu).toBeHidden();
  await expect.poll(() => trackNames(agent)).toEqual(["Bass", "MIDI 1"]);
  await page.waitForTimeout(300);
  expect((await agent.call("transport.get", {})).playing).toBe(false);
  await expect(transportGroup(page).getByRole("button", { name: "Play" })).toHaveAttribute(
    "aria-pressed",
    "false",
  );

  // Outside a menu Space still toggles playback.
  await page.keyboard.press("Space");
  await expect.poll(async () => (await agent.call("transport.get", {})).playing).toBe(true);
});

test("T-095 AC3 holding Ctrl+T (key repeat) adds exactly one track", async ({ page, agent }) => {
  await openUi(page);
  await page.keyboard.down("Control");
  // The first keydown is a press; the following ones are auto-repeats (KeyboardEvent.repeat = true).
  for (let i = 0; i < 6; i++) await page.keyboard.down("t");
  await page.keyboard.up("t");
  await page.keyboard.up("Control");

  await expect.poll(() => trackNames(agent)).toEqual(["Audio 1"]);
  await page.waitForTimeout(400);
  expect(await trackNames(agent)).toEqual(["Audio 1"]);
  await expect(rows(page)).toHaveCount(1);

  // Holding Ctrl+Shift+T likewise adds one MIDI track.
  await page.keyboard.down("Control");
  await page.keyboard.down("Shift");
  for (let i = 0; i < 4; i++) await page.keyboard.down("T");
  await page.keyboard.up("T");
  await page.keyboard.up("Shift");
  await page.keyboard.up("Control");
  await expect.poll(() => trackNames(agent)).toEqual(["Audio 1", "MIDI 1"]);
  await page.waitForTimeout(400);
  expect(await trackNames(agent)).toEqual(["Audio 1", "MIDI 1"]);
});

test("T-095 Loop click right after an agent's toggle switches from the newest state", async ({
  page,
  agent,
}) => {
  // Holds back the UI's transport.get answers once a project.changed has reached it, so the transport
  // store still has the loop state from before the agent's toggle when the button is clicked.
  let armed = false;
  let delaying = false;
  const pollIds = new Set<unknown>();
  await page.routeWebSocket(engineUrl(), (ws) => {
    const server = ws.connectToServer();
    ws.onMessage((message) => {
      const request = parse(message);
      if (request?.["method"] === "transport.get") pollIds.add(request["id"]);
      server.send(message);
    });
    server.onMessage((message) => {
      const answer = parse(message);
      if (armed && answer?.["method"] === "project.changed") delaying = true;
      if (delaying && answer !== null && pollIds.has(answer["id"])) {
        setTimeout(() => ws.send(message), 1500);
        return;
      }
      ws.send(message);
    });
  });
  await openUi(page);
  const loopButton = transportGroup(page).getByRole("button", { name: "Loop" });
  await expect(loopButton).toHaveAttribute("aria-pressed", "false");
  // Let a stopped-state poll land so the store holds loop.enabled = false.
  await page.waitForTimeout(600);

  armed = true;
  await agent.call("transport.setLoop", { enabled: true });
  await expect(loopButton).toHaveAttribute("aria-pressed", "true");
  await loopButton.click();

  await expect.poll(async () => (await agent.call("transport.get", {})).loop.enabled).toBe(false);
  await expect(loopButton).toHaveAttribute("aria-pressed", "false");
  await page.waitForTimeout(1700);
  expect((await agent.call("transport.get", {})).loop.enabled).toBe(false);
  await expect(loopButton).toHaveAttribute("aria-pressed", "false");
});

test("T-095 a header mounted again after its focus request was applied does not take focus", async ({
  page,
  agent,
}) => {
  const [bassId] = await createTracks(agent, ["Bass", "Drums"]);
  if (bassId === undefined) throw new Error("tracks not created");
  await openUi(page);
  // Finishing a rename asks for focus on the header.
  await header(page, bassId).dblclick();
  await page.getByRole("textbox", { name: "Rename Bass" }).fill("Sub Bass");
  await page.keyboard.press("Enter");
  await expect(header(page, bassId)).toBeFocused();

  const tempo = transportGroup(page).getByLabel("Tempo");
  await tempo.focus();
  await expect(tempo).toBeFocused();
  // The agent deletes the track and undoes it: the same header mounts again.
  await agent.call("track.delete", { trackId: bassId });
  await expect(header(page, bassId)).toHaveCount(0);
  await agent.call("edit.undo", {});
  await expect(header(page, bassId)).toBeVisible();
  await page.waitForTimeout(200);
  await expect(tempo).toBeFocused();
});

test("T-095 a header drop after an agent changed the track list uses the current rows", async ({
  page,
  agent,
}) => {
  const [aId, bId] = await createTracks(agent, ["A", "B", "C"]);
  if (aId === undefined || bId === undefined) throw new Error("tracks not created");
  await openUi(page);
  const from = await boxOf(header(page, bId));
  const c = await boxOf(rows(page).nth(2));
  const dropY = c.y + c.height * 0.9;
  // Drag B below C (it would become the last track).
  await page.mouse.move(from.x + 40, from.y + from.height / 2);
  await page.mouse.down();
  await page.mouse.move(from.x + 40, dropY, { steps: 8 });
  await expect(rows(page).nth(2)).toHaveAttribute("data-drop", "after");
  // Meanwhile the agent deletes A: B is now first and only one track is left below it.
  await agent.call("track.delete", { trackId: aId });
  await expect(rows(page)).toHaveCount(2);
  await page.mouse.up();
  await expect.poll(() => trackNames(agent)).toEqual(["C", "B"]);
  await expect(page.locator("[data-drop]")).toHaveCount(0);
});

test("T-095 a context menu with every item disabled takes focus and closes with Escape", async ({
  page,
  agent,
}) => {
  const [bassId] = await createTracks(agent, ["Bass"]);
  if (bassId === undefined) throw new Error("track not created");
  const link = await controllableConnection(page);
  await openUi(page);
  link.setOffline(true);
  await expect(connection(page)).not.toHaveText("Connected");

  await header(page, bassId).click({ button: "right" });
  const menu = page.getByRole("menu", { name: "Track" });
  await expect(menu).toBeVisible();
  await expect(menu.getByRole("menuitem")).toHaveCount(4);
  await expect(menu.locator('[role="menuitem"]:not([disabled])')).toHaveCount(0);
  await expect(menu).toBeFocused();
  await page.keyboard.press("Escape");
  await expect(menu).toBeHidden();
  link.setOffline(false);
});

test("T-095 a rename in progress ends on disconnect and does not come back on reconnect", async ({
  page,
  agent,
}) => {
  const [bassId] = await createTracks(agent, ["Bass"]);
  if (bassId === undefined) throw new Error("track not created");
  const link = await controllableConnection(page);
  await openUi(page);
  await header(page, bassId).dblclick();
  const input = page.getByRole("textbox", { name: "Rename Bass" });
  await expect(input).toBeVisible();

  link.setOffline(true);
  await expect(connection(page)).not.toHaveText("Connected");
  await expect(input).toHaveCount(0);
  link.setOffline(false);
  await expect(connection(page)).toHaveText("Connected", { timeout: 10_000 });
  await expect(page.getByRole("button", { name: "Add MIDI track" })).toBeEnabled();
  await page.waitForTimeout(300);
  await expect(input).toHaveCount(0);
  await expect(header(page, bassId)).toContainText("Bass");
  expect(await trackNames(agent)).toEqual(["Bass"]);
});
