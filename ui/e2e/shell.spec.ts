// T-012: the UI reports to the desktop app (JUCE WebBrowserComponent, window.__JUCE__.backend) that it has received
// project.get over the WebSocket bridge. The desktop app's --smoke-test (Windows CI) waits for exactly this event;
// here a fake backend stands in for JUCE. Since T-096 each event is ASCII JSON text (ui/src/shell/asciiJson.ts).
import { mkdtempSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { expect, openUi, test } from "./fixtures";

interface RecordedEvent {
  eventId: string;
  /** The payload as sent: ASCII JSON text. */
  raw: string;
  payload: { type: string; status?: string; trackCount?: number; title?: string };
}

declare global {
  interface Window {
    __shellEvents?: RecordedEvent[];
  }
}

test("T-012 AC2 UI tells the desktop shell when it received project.get over the bridge", async ({
  page,
  agent,
}) => {
  await agent.call("track.create", { kind: "midi" });
  await page.addInitScript(() => {
    const events: RecordedEvent[] = [];
    window.__shellEvents = events;
    // Same shape as JUCE's injected backend (modules/juce_gui_extra/native/javascript/check_native_interop.js).
    window.__JUCE__ = {
      backend: {
        emitEvent: (eventId: string, payload: unknown) => {
          // JUCE serialises the payload with JSON.stringify; the app then decodes our JSON text.
          const raw = JSON.parse(JSON.stringify(payload)) as string;
          events.push({ eventId, raw, payload: JSON.parse(raw) as RecordedEvent["payload"] });
        },
      },
    };
  });

  await openUi(page);

  await expect
    .poll(async () => page.evaluate(() => window.__shellEvents ?? []))
    .toEqual(
      expect.arrayContaining([
        expect.objectContaining({
          eventId: "vibeShell",
          payload: { type: "connectionStatus", status: "open" },
        }),
        expect.objectContaining({ eventId: "vibeShell", payload: { type: "projectLoaded", trackCount: 1 } }),
      ]),
    );
});

test("T-096 AC2 the window title with non-ASCII characters reaches the shell as ASCII JSON text", async ({
  page,
  agent,
}) => {
  await page.addInitScript(() => {
    const events: RecordedEvent[] = [];
    window.__shellEvents = events;
    window.__JUCE__ = {
      backend: {
        emitEvent: (eventId: string, payload: unknown) => {
          const raw = JSON.parse(JSON.stringify(payload)) as string;
          events.push({ eventId, raw, payload: JSON.parse(raw) as RecordedEvent["payload"] });
        },
      },
    };
  });
  await openUi(page);
  await expect(page).toHaveTitle("Untitled — Vibe DAW");

  // A project whose name is not ASCII.
  const folder = mkdtempSync(join(tmpdir(), "vibe-e2e-t096-"));
  await agent.call("project.save", { path: join(folder, "Piosenka żółw.vibe") });
  await expect(page).toHaveTitle("Piosenka żółw — Vibe DAW");

  // The last title event ("Vibe DAW" and "Untitled — Vibe DAW" came before it).
  const titleEvent = async (): Promise<RecordedEvent | undefined> =>
    (await page.evaluate(() => window.__shellEvents ?? []))
      .filter((event) => event.payload.type === "title")
      .at(-1);
  await expect.poll(async () => (await titleEvent())?.payload.title).toBe("Piosenka żółw — Vibe DAW");
  const event = await titleEvent();
  expect(event?.raw).toBe(
    String.raw`{"type":"title","title":"Piosenka \u017c\u00f3\u0142w \u2014 Vibe DAW"}`,
  );
  expect(
    (await page.evaluate(() => window.__shellEvents ?? [])).some(
      (recorded) => recorded.raw === String.raw`{"type":"title","title":"Untitled \u2014 Vibe DAW"}`,
    ),
  ).toBe(true);
  // Every event the shell received is pure ASCII (JUCE's Linux WebView backend asserts on anything else).
  const events = await page.evaluate(() => window.__shellEvents ?? []);
  for (const recorded of events) expect(recorded.raw).toMatch(/^[\x20-\x7e]*$/);
  rmSync(folder, { recursive: true, force: true });
});

test("T-012 UI works without the desktop shell (no window.__JUCE__)", async ({ page }) => {
  await openUi(page);
  expect(await page.evaluate(() => typeof window.__JUCE__)).toBe("undefined");
});

test("the top bar shows the app icon", async ({ page }) => {
  await openUi(page);

  const icon = page.getByTestId("app-icon");
  await expect(icon).toBeVisible();
  // A missing or broken image has no natural size.
  await expect.poll(() => icon.evaluate((image: HTMLImageElement) => image.naturalWidth)).toBeGreaterThan(0);
});
