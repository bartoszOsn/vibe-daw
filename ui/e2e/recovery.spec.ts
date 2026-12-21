// T-086: after an engine is killed with unsaved work, the UI connected to the restarted engine offers the work
// ("Recover unsaved work?", recovery.list) and Restore brings it back (recovery.restore). Uses its own engines with
// their own temporary HOME (the shared engine of the other tests never has recoverable work). Screenshot for the report.
import type { ChildProcess } from "node:child_process";
import { mkdirSync, mkdtempSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { EngineClient } from "../src/engine/rpcClient";
import { expect, test } from "./fixtures";
import { engineBinary, startEngine, stopEngine } from "./global-setup";

const repoRoot = resolve(dirname(fileURLToPath(import.meta.url)), "../..");
const reportDir = resolve(repoRoot, "docs/reports/T-086");

function isolatedEnv(home: string): NodeJS.ProcessEnv {
  const dirs = {
    HOME: home,
    USERPROFILE: home,
    XDG_CONFIG_HOME: join(home, ".config"),
    APPDATA: join(home, "AppData", "Roaming"),
    LOCALAPPDATA: join(home, "AppData", "Local"),
    TMPDIR: home,
    TMP: home,
    TEMP: home,
  };
  for (const dir of Object.values(dirs)) mkdirSync(dir, { recursive: true });
  const env: NodeJS.ProcessEnv = { ...process.env, ...dirs };
  delete env["DISPLAY"];
  return env;
}

function killed(engine: ChildProcess): Promise<void> {
  return new Promise((done) => {
    engine.once("exit", () => done());
    engine.kill("SIGKILL");
  });
}

test("T-086 the UI offers unsaved work of a killed engine and restores it", async ({ page }) => {
  test.setTimeout(120_000);
  const home = mkdtempSync(join(tmpdir(), "vibe-ui-recovery-"));
  const env = isolatedEnv(home);
  const engines: ChildProcess[] = [];
  try {
    const first = await startEngine(engineBinary(), env);
    first.engine.removeAllListeners("exit");
    engines.push(first.engine);
    const agent = new EngineClient(`ws://127.0.0.1:${String(first.port)}`, { reconnect: false });
    await agent.connect();
    await agent.call("settings.set", { autosave: { intervalSeconds: 1 } });
    await agent.call("track.create", { kind: "midi", name: "Rescued idea" });
    const expected = await agent.call("project.get", {});
    agent.close();
    await new Promise((done) => setTimeout(done, 3_500)); // interval 1 s + timer tick + margin
    await killed(first.engine);

    const second = await startEngine(engineBinary(), env);
    second.engine.removeAllListeners("exit");
    engines.push(second.engine);
    const url = `ws://127.0.0.1:${String(second.port)}`;
    await page.goto(`${process.env["VIBE_E2E_UI_URL"] ?? ""}/?engine=${encodeURIComponent(url)}`);

    const dialog = page.getByRole("alertdialog", { name: "Recover unsaved work?" });
    await expect(dialog).toBeVisible();
    await expect(dialog).toContainText('"Untitled" (1 track)');
    mkdirSync(reportDir, { recursive: true });
    await page.screenshot({ path: resolve(reportDir, "recovery-dialog.png") });

    await dialog.getByRole("button", { name: "Restore" }).click();
    await expect(dialog).toHaveCount(0);
    // The dialog steps aside while the unsaved-changes check runs; the restored project arrives after it.
    await expect(page.getByText("Rescued idea").first()).toBeVisible();

    const check = new EngineClient(url, { reconnect: false });
    await check.connect();
    const restored = await check.call("project.get", {});
    check.close();
    expect(restored.dirty).toBe(true);
    expect(restored.tracks).toEqual(expected.tracks);
    await expect(page.getByText("Rescued idea").first()).toBeVisible();
  } finally {
    for (const engine of engines) await stopEngine(engine);
    rmSync(home, { recursive: true, force: true });
  }
});

/** Starts an engine in `env`, leaves unsaved work in it ("Rescued idea") and kills it. */
async function leaveRecoverableWork(env: NodeJS.ProcessEnv, engines: ChildProcess[]): Promise<void> {
  const first = await startEngine(engineBinary(), env);
  first.engine.removeAllListeners("exit");
  engines.push(first.engine);
  const agent = new EngineClient(`ws://127.0.0.1:${String(first.port)}`, { reconnect: false });
  await agent.connect();
  await agent.call("settings.set", { autosave: { intervalSeconds: 1 } });
  await agent.call("track.create", { kind: "midi", name: "Rescued idea" });
  agent.close();
  await new Promise((done) => setTimeout(done, 3_500));
  await killed(first.engine);
}

async function restartedEngine(env: NodeJS.ProcessEnv, engines: ChildProcess[]): Promise<string> {
  const second = await startEngine(engineBinary(), env);
  second.engine.removeAllListeners("exit");
  engines.push(second.engine);
  return `ws://127.0.0.1:${String(second.port)}`;
}

test("T-086 Restore asks about the open project's unsaved changes first", async ({ page }) => {
  test.setTimeout(120_000);
  const home = mkdtempSync(join(tmpdir(), "vibe-ui-recovery-"));
  const env = isolatedEnv(home);
  const engines: ChildProcess[] = [];
  try {
    await leaveRecoverableWork(env, engines);
    const url = await restartedEngine(env, engines);
    // An agent has unsaved work in the running engine before the UI connects.
    const agent = new EngineClient(url, { reconnect: false });
    await agent.connect();
    await agent.call("track.create", { kind: "audio", name: "Agent work" });

    await page.goto(`${process.env["VIBE_E2E_UI_URL"] ?? ""}/?engine=${encodeURIComponent(url)}`);
    const recovery = page.getByRole("alertdialog", { name: "Recover unsaved work?" });
    const unsaved = page.getByRole("alertdialog", { name: "Save changes?" });
    await recovery.getByRole("button", { name: "Restore" }).click();
    await expect(unsaved).toBeVisible();
    await expect(recovery).toHaveCount(0);

    // Cancel keeps the agent's work and offers the recovered work again.
    await unsaved.getByRole("button", { name: "Cancel" }).click();
    await expect(recovery).toBeVisible();
    let current = await agent.call("project.get", {});
    expect(current.dirty).toBe(true);
    expect(current.tracks.map((track) => track.name)).toEqual(["Agent work"]);

    // Don't save: the recovered work replaces it.
    await recovery.getByRole("button", { name: "Restore" }).click();
    await unsaved.getByRole("button", { name: "Don't save" }).click();
    await expect(recovery).toHaveCount(0);
    await expect(page.getByText("Rescued idea").first()).toBeVisible();
    current = await agent.call("project.get", {});
    expect(current.tracks.map((track) => track.name)).toEqual(["Rescued idea"]);
    agent.close();
  } finally {
    for (const engine of engines) await stopEngine(engine);
    rmSync(home, { recursive: true, force: true });
  }
});

test("T-086 a read-only connection does not offer recovery", async ({ page }) => {
  test.setTimeout(120_000);
  const home = mkdtempSync(join(tmpdir(), "vibe-ui-recovery-"));
  const env = isolatedEnv(home);
  const engines: ChildProcess[] = [];
  try {
    await leaveRecoverableWork(env, engines);
    const url = await restartedEngine(env, engines);
    const readOnlyUrl = `${url}/?access=read`;
    await page.goto(`${process.env["VIBE_E2E_UI_URL"] ?? ""}/?engine=${encodeURIComponent(readOnlyUrl)}`);
    await expect(page.locator(".statusbar")).toContainText("0 tracks"); // connected: project.get works read-only
    // Give the prompt time to appear if it were going to.
    await page.waitForTimeout(1_500);
    await expect(page.getByRole("alertdialog", { name: "Recover unsaved work?" })).toHaveCount(0);

    const check = new EngineClient(url, { reconnect: false });
    await check.connect();
    expect((await check.call("recovery.list", {})).entries).toHaveLength(1); // still there for a full connection
    check.close();
  } finally {
    for (const engine of engines) await stopEngine(engine);
    rmSync(home, { recursive: true, force: true });
  }
});
