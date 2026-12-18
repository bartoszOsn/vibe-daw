// Shared test helpers: an "agent" RPC client (Node, same typed client as the UI) and a page opened on
// the UI connected to the test engine.
import { test as base, expect, type Page } from "@playwright/test";
import { EngineClient } from "../src/engine/rpcClient";

function requireEnv(name: string): string {
  const value = process.env[name];
  if (value === undefined) throw new Error(`${name} is not set; run the tests with playwright.config.ts`);
  return value;
}

export const engineUrl = (): string => requireEnv("VIBE_E2E_ENGINE_URL");
export const uiUrl = (): string => requireEnv("VIBE_E2E_UI_URL");

/** Opens the UI against the test engine and waits until it is connected and has loaded the project. */
export async function openUi(page: Page): Promise<void> {
  await page.goto(`${uiUrl()}/?engine=${encodeURIComponent(engineUrl())}`);
  await expect(page.getByRole("status", { name: "Engine connection" })).toHaveText("Connected");
  await expect(page.getByRole("button", { name: "Add MIDI track" })).toBeEnabled();
}

export const test = base.extend<{ agent: EngineClient }>({
  // A separate client acting like the AI agent (MCP server). Each test starts from a new empty project.
  // Playwright requires an object destructuring pattern for the fixtures argument.
  // eslint-disable-next-line no-empty-pattern
  agent: async ({}, use) => {
    const agent = new EngineClient(engineUrl(), { reconnect: false });
    await agent.connect();
    await agent.call("project.new", {});
    await use(agent);
    agent.close();
  },
});

export { expect };
