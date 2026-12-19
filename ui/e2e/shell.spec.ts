// T-012: the UI reports to the desktop app (JUCE WebBrowserComponent, window.__JUCE__.backend) that it has received
// project.get over the WebSocket bridge. The desktop app's --smoke-test (Windows CI) waits for exactly this event;
// here a fake backend stands in for JUCE.
import { expect, openUi, test } from "./fixtures";

interface RecordedEvent {
  eventId: string;
  payload: { type: string; status?: string; trackCount?: number };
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
          events.push({ eventId, payload: JSON.parse(JSON.stringify(payload)) as RecordedEvent["payload"] });
        },
      },
    };
  });

  await openUi(page);

  await expect
    .poll(async () => page.evaluate(() => window.__shellEvents ?? []))
    .toEqual(
      expect.arrayContaining([
        { eventId: "vibeShell", payload: { type: "connectionStatus", status: "open" } },
        { eventId: "vibeShell", payload: { type: "projectLoaded", trackCount: 1 } },
      ]),
    );
});

test("T-012 UI works without the desktop shell (no window.__JUCE__)", async ({ page }) => {
  await openUi(page);
  expect(await page.evaluate(() => typeof window.__JUCE__)).toBe("undefined");
});
