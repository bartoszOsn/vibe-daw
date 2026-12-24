// Shared test helpers: an "agent" RPC client (Node, same typed client as the UI) and a page opened on
// the UI connected to the test engine.
import { test as base, expect, type Page, type WebSocketRoute } from "@playwright/test";
import { EngineClient, RpcError } from "../src/engine/rpcClient";
import { exitedMessage, explainEngineFailure, rejectedMessage } from "./engineMonitor";

function requireEnv(name: string): string {
  const value = process.env[name];
  if (value === undefined) throw new Error(`${name} is not set; run the tests with playwright.config.ts`);
  return value;
}

export const engineUrl = (): string => requireEnv("VIBE_E2E_ENGINE_URL");
export const uiUrl = (): string => requireEnv("VIBE_E2E_UI_URL");
/** T-114: the folder where the global setup records the shared engine's stderr and exit (engineMonitor.ts). */
export const sharedEngineDir = (): string => requireEnv("VIBE_E2E_ENGINE_DIR");
export const SHARED_ENGINE = "the shared engine";

/** How long the agent fixture waits for the connection and project.new together (milliseconds normally). With the
    ~2 s explainEngineFailure needs, a failure is reported well inside Playwright's default 30 s test timeout. */
const AGENT_SETUP_TIMEOUT_MS = 15_000;

function withTimeout<T>(promise: Promise<T>, ms: number, what: string): Promise<T> {
  let timer: ReturnType<typeof setTimeout> | undefined;
  const timeout = new Promise<never>((_, reject) => {
    timer = setTimeout(() => reject(new Error(`${what} timed out after ${String(ms)} ms`)), ms);
  });
  return Promise.race([promise, timeout]).finally(() => clearTimeout(timer));
}

/**
 * T-114: connects an agent client to the engine at `url` and starts a new project. If the engine monitored in
 * `dir` has exited, or does not answer within `timeoutMs` (connection and project.new together), throws an error
 * naming `label`, its exit code/signal (or that it still runs but stopped responding) and its last stderr lines. An
 * engine that answers with an error is reported as such (not as a hang).
 */
export async function connectAgent(
  url: string,
  dir: string,
  {
    label = SHARED_ENGINE,
    timeoutMs = AGENT_SETUP_TIMEOUT_MS,
    start = (agent, callTimeoutMs) => agent.call("project.new", {}, { timeoutMs: callTimeoutMs }),
  }: {
    label?: string;
    timeoutMs?: number;
    /** The first request after connecting (default project.new); engineMonitor.spec.ts makes it fail. */
    start?: (agent: EngineClient, timeoutMs: number) => Promise<unknown>;
  } = {},
): Promise<EngineClient> {
  const exited = exitedMessage(label, dir);
  if (exited !== undefined) throw new Error(exited);
  const agent = new EngineClient(url, { reconnect: false });
  const deadline = Date.now() + timeoutMs;
  try {
    await withTimeout(agent.connect(), timeoutMs, `connecting to ${url}`);
    await start(agent, Math.max(1, deadline - Date.now()));
    return agent;
  } catch (error) {
    agent.close();
    // An RPC error from the engine (code != 0) means it runs and answers; code 0 is a timeout or a lost connection.
    if (error instanceof RpcError && error.code !== 0)
      throw new Error(rejectedMessage(label, dir, String(error)), { cause: error });
    throw new Error(await explainEngineFailure(label, dir, String(error)), { cause: error });
  }
}

/** Opens the UI against the test engine and waits until it is connected and has loaded the project. */
export async function openUi(page: Page): Promise<void> {
  await page.goto(`${uiUrl()}/?engine=${encodeURIComponent(engineUrl())}`);
  try {
    await expect(page.getByRole("status", { name: "Engine connection" })).toHaveText("Connected");
    await expect(page.getByRole("button", { name: "Add MIDI track" })).toBeEnabled();
  } catch (error) {
    // T-114: name a dead shared engine instead of only "Disconnected".
    const exited = exitedMessage(SHARED_ENGINE, sharedEngineDir());
    if (exited !== undefined) throw new Error(`${exited}\n\n${String(error)}`, { cause: error });
    throw error;
  }
}

/**
 * Routes the UI's engine connection through Playwright so a test can cut it: while offline every socket
 * (and every reconnect attempt) is closed at once. Must be called before openUi.
 */
export async function controllableConnection(page: Page): Promise<{ setOffline(offline: boolean): void }> {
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

export const test = base.extend<{ agent: EngineClient }>({
  // A separate client acting like the AI agent (MCP server). Each test starts from a new empty project.
  // Playwright requires an object destructuring pattern for the fixtures argument.
  // eslint-disable-next-line no-empty-pattern
  agent: async ({}, use) => {
    const agent = await connectAgent(engineUrl(), sharedEngineDir());
    await use(agent);
    agent.close();
  },
});

export { expect };
