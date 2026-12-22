// Starts a headless engine and a `vite preview` server of the built UI (run `vite build` first;
// `pnpm test:e2e` does). Returns the teardown that stops both.
// The engine runs with an isolated temporary HOME / XDG_CONFIG_HOME / APPDATA (removed in teardown) so
// a test run never reads or writes the user's real settings (e.g. ~/.config/VibeDAW).
import { type ChildProcess, spawn } from "node:child_process";
import { existsSync, mkdirSync, mkdtempSync, rmSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { dirname, join, resolve } from "node:path";
import { createInterface } from "node:readline";
import { fileURLToPath } from "node:url";
import { preview } from "vite";

const uiDir = resolve(dirname(fileURLToPath(import.meta.url)), "..");
const repoRoot = resolve(uiDir, "..");

export function engineBinary(): string {
  const fromEnv = process.env["VIBE_ENGINE_BIN"];
  const bin = resolve(repoRoot, fromEnv ?? "build/linux-debug/bin/vibe-engine");
  if (!existsSync(bin)) {
    throw new Error(`vibe-engine not found at ${bin}; build the engine or set VIBE_ENGINE_BIN`);
  }
  return bin;
}

/** Environment for the engine with every per-user settings location inside `home`. `fakeMcpServer` (default
    true) also points VIBE_MCP_SERVER at a stand-in entry (fakeMcpServerEntry); tests that start an engine of their
    own (T-075, T-076) pass false, so they leave the shared VIBE_E2E_MCP_SERVER alone. */
export function isolatedEnv(
  home: string,
  { fakeMcpServer = true }: { fakeMcpServer?: boolean } = {},
): NodeJS.ProcessEnv {
  const dirs = {
    HOME: home,
    USERPROFILE: home,
    XDG_CONFIG_HOME: join(home, ".config"),
    APPDATA: join(home, "AppData", "Roaming"),
    LOCALAPPDATA: join(home, "AppData", "Local"),
    // T-018: the engine's temp files stay inside `home` too.
    TMPDIR: home,
    TMP: home,
    TEMP: home,
  };
  for (const dir of Object.values(dirs)) mkdirSync(dir, { recursive: true });
  const env: NodeJS.ProcessEnv = { ...process.env, ...dirs };
  if (fakeMcpServer) env["VIBE_MCP_SERVER"] = fakeMcpServerEntry(home);
  delete env["DISPLAY"];
  return env;
}

/** T-099: a stand-in MCP server entry (in a folder with a space) that app.getMcpInfo reports through the engine's
    VIBE_MCP_SERVER, so the "Connect AI" dialog does not depend on whether mcp-server/dist was built. */
function fakeMcpServerEntry(home: string): string {
  const entry = join(home, "Vibe Tools", "mcp-server", "dist", "main.js");
  mkdirSync(dirname(entry), { recursive: true });
  writeFileSync(entry, "// stand-in for the Vibe DAW MCP server (ui e2e)\n");
  process.env["VIBE_E2E_MCP_SERVER"] = entry;
  return entry;
}

/** Starts `vibe-engine --headless --port 0` plus `extraArgs` (e.g. `--test-devices`, ADR-097, T-075/T-076) and reads its port. */
export function startEngine(
  bin: string,
  env: NodeJS.ProcessEnv,
  extraArgs: readonly string[] = [],
): Promise<{ engine: ChildProcess; port: number }> {
  return new Promise((resolvePort, reject) => {
    const engine = spawn(bin, ["--headless", "--port", "0", ...extraArgs], {
      stdio: ["ignore", "pipe", "inherit"],
      env,
    });
    const timer = setTimeout(() => {
      engine.kill("SIGKILL");
      reject(new Error("vibe-engine did not print VIBE_RPC_PORT within 60 s"));
    }, 60_000);
    engine.once("error", (error) => {
      clearTimeout(timer);
      reject(error);
    });
    engine.once("exit", (code, signal) => {
      clearTimeout(timer);
      reject(new Error(`vibe-engine exited early (code ${String(code)}, signal ${String(signal)})`));
    });
    if (engine.stdout === null) throw new Error("vibe-engine stdout is not piped");
    const lines = createInterface({ input: engine.stdout });
    lines.on("line", (line) => {
      const match = /^VIBE_RPC_PORT=(\d+)$/.exec(line.trim());
      if (match?.[1] !== undefined) {
        clearTimeout(timer);
        resolvePort({ engine, port: Number(match[1]) });
      }
    });
  });
}

export function stopEngine(engine: ChildProcess): Promise<void> {
  if (engine.exitCode !== null || engine.signalCode !== null) return Promise.resolve();
  return new Promise((done) => {
    const force = setTimeout(() => engine.kill("SIGKILL"), 10_000);
    engine.once("exit", () => {
      clearTimeout(force);
      done();
    });
    engine.kill("SIGTERM");
  });
}

export default async function globalSetup(): Promise<() => Promise<void>> {
  const bin = engineBinary();
  const home = mkdtempSync(join(tmpdir(), "vibe-ui-e2e-"));
  const removeHome = (): void => rmSync(home, { recursive: true, force: true });
  let engine: ChildProcess;
  let port: number;
  try {
    ({ engine, port } = await startEngine(bin, isolatedEnv(home)));
  } catch (error) {
    removeHome();
    throw error;
  }
  engine.removeAllListeners("exit");
  try {
    const server = await preview({
      root: uiDir,
      configFile: resolve(uiDir, "vite.config.ts"),
      logLevel: "warn",
      preview: { host: "127.0.0.1", port: 0, strictPort: false },
    });
    const address = server.httpServer.address();
    if (address === null || typeof address === "string") throw new Error("vite preview has no TCP address");

    process.env["VIBE_E2E_ENGINE_URL"] = `ws://127.0.0.1:${port}`;
    process.env["VIBE_E2E_UI_URL"] = `http://127.0.0.1:${address.port}`;

    return async () => {
      await server.close();
      await stopEngine(engine);
      removeHome();
    };
  } catch (error) {
    await stopEngine(engine);
    removeHome();
    throw error;
  }
}
