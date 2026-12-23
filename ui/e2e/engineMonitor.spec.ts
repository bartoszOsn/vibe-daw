// T-114: when an engine the tests use exits or stops responding, the fixtures name it, its exit code/signal and
// its last stderr lines (engineMonitor.ts). Uses dedicated engines (never the shared one), killed or stopped on
// purpose, and the same connectAgent the agent fixture uses for the shared engine.
import { type ChildProcess, execFileSync } from "node:child_process";
import { existsSync, mkdirSync, mkdtempSync, readFileSync, rmSync } from "node:fs";
import { tmpdir } from "node:os";
import { join } from "node:path";
import { captureBacktrace, captureRequestedBacktrace } from "./engineMonitor";
import { connectAgent, expect, test } from "./fixtures";
import { engineBinary, isolatedEnv, startEngine, stopEngine } from "./global-setup";

let home = "";
let engine: ChildProcess | undefined;

test.beforeEach(() => {
  home = mkdtempSync(join(tmpdir(), "vibe-ui-monitor-"));
});

test.afterEach(async () => {
  try {
    if (engine !== undefined) {
      engine.kill("SIGCONT");
      await stopEngine(engine);
    }
  } finally {
    engine = undefined;
    rmSync(home, { recursive: true, force: true });
  }
});

async function dedicatedEngine(): Promise<{ url: string; dir: string; engine: ChildProcess }> {
  const dir = join(home, "monitor");
  const started = await startEngine(
    engineBinary(),
    isolatedEnv(join(home, "home"), { fakeMcpServer: false }),
    [],
    dir,
  );
  engine = started.engine;
  return { url: `ws://127.0.0.1:${String(started.port)}`, dir, engine: started.engine };
}

function exited(child: ChildProcess): Promise<void> {
  if (child.exitCode !== null || child.signalCode !== null) return Promise.resolve();
  return new Promise((resolve) => child.once("exit", () => resolve()));
}

test("T-114 AC1 an engine killed with a signal: the fixture names the signal and shows its last stderr lines", async () => {
  test.setTimeout(90_000);
  const { url, dir, engine: dedicated } = await dedicatedEngine();
  // The engine works: the fixture connects and starts a project (the engine logs "Edit loaded in" to stderr).
  const agent = await connectAgent(url, dir, { label: "the test engine" });
  agent.close();
  dedicated.kill("SIGKILL");
  await exited(dedicated);

  const error = await connectAgent(url, dir, { label: "the test engine" }).then(
    () => undefined,
    (failure: unknown) => failure,
  );
  expect(error).toBeInstanceOf(Error);
  const message = (error as Error).message;
  console.log(`T-114 fixture message:\n${message}`); // evidence for the report
  expect(message).toMatch(/^the test engine exited with signal SIGKILL; last stderr lines:\n/);
  expect(message).toContain("  | Edit loaded in");
  // The stderr log and the exit record are kept in the folder (for the shared engine: ui/test-results/shared-engine).
  expect(readFileSync(join(dir, "engine-stderr.log"), "utf8")).toContain("Edit loaded in");
  expect(JSON.parse(readFileSync(join(dir, "engine-exit.json"), "utf8"))).toMatchObject({
    code: null,
    signal: "SIGKILL",
  });
});

/** Whether this machine lets gdb attach to an engine that is not its descendant: root, or passwordless sudo. */
function backtraceObtainable(): boolean {
  const succeeds = (command: string, args: string[]): boolean => {
    try {
      execFileSync(command, args, { stdio: "ignore", timeout: 10_000 });
      return true;
    } catch {
      return false;
    }
  };
  if (!succeeds("gdb", ["--version"])) return false;
  return process.getuid?.() === 0 || succeeds("sudo", ["-n", "gdb", "--version"]);
}

test("T-114 AC1 an engine that stops responding: the fixture says it still runs and shows its last stderr lines", async () => {
  test.setTimeout(240_000);
  const { url, dir, engine: dedicated } = await dedicatedEngine();
  dedicated.kill("SIGSTOP"); // frozen: the port stays open but nothing answers
  const started = Date.now();
  const error = await connectAgent(url, dir, { label: "the test engine", timeoutMs: 2_000 }).then(
    () => undefined,
    (failure: unknown) => failure,
  );
  // The failure is reported within the timeout plus the ~2 s exit wait: gdb does not run inside the test.
  expect(Date.now() - started).toBeLessThan(10_000);
  expect(error).toBeInstanceOf(Error);
  const message = (error as Error).message;
  console.log(`T-114 fixture message:\n${message}`); // evidence for the report
  expect(message).toContain(
    `the test engine (pid ${String(dedicated.pid)}) is still running but stopped responding`,
  );
  expect(message).toContain("timed out after 2000 ms");
  expect(message).toMatch(/last stderr lines:\n {2}\| /);
  // The message never claims a backtrace exists; it names the file the capture after the tests writes.
  const backtraceFile = join(dir, "engine-backtrace.txt");
  expect(message).toContain(
    `its thread backtraces are requested (gdb, after the tests) into ${backtraceFile}`,
  );
  expect(existsSync(backtraceFile)).toBe(false);

  // What the global teardown does for the shared engine.
  const captured = await captureRequestedBacktrace(dir);
  if (backtraceObtainable()) {
    expect(captured).toBe(backtraceFile);
    expect(readFileSync(backtraceFile, "utf8")).toContain("Thread ");
  } else if (captured === undefined) {
    expect(existsSync(backtraceFile)).toBe(false);
    expect(existsSync(join(dir, "engine-backtrace-failed.txt"))).toBe(true);
  } else {
    expect(readFileSync(captured, "utf8")).toContain("Thread ");
  }
});

test("T-114 AC1 gdb output that lists no threads (it could not attach) is not saved as a backtrace", async () => {
  const dir = join(home, "no-attach");
  mkdirSync(dir, { recursive: true });
  // No such process: gdb prints an error and exits 0, as when ptrace is refused.
  const captured = await captureBacktrace(dir, 0x3fffffff);
  expect(captured).toBeUndefined();
  expect(existsSync(join(dir, "engine-backtrace.txt"))).toBe(false);
});

test("T-114 AC1 an engine that answers with an error is reported as rejecting the request, not as hung", async () => {
  test.setTimeout(90_000);
  const { url, dir } = await dedicatedEngine();
  const error = await connectAgent(url, dir, {
    label: "the test engine",
    // An unknown method: the engine answers with a JSON-RPC error (method not found). The cast is the point.
    start: (agent, timeoutMs) => agent.call("no.such.method" as "project.new", {}, { timeoutMs }),
  }).then(
    () => undefined,
    (failure: unknown) => failure,
  );
  expect(error).toBeInstanceOf(Error);
  const message = (error as Error).message;
  expect(message).toMatch(/^the test engine rejected the request \(RpcError: .+\); last stderr lines:\n/);
  expect(message).not.toContain("stopped responding");
  expect(existsSync(join(dir, "engine-hang.json"))).toBe(false);
});
