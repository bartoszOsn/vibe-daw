// T-114: diagnostics for an engine the e2e tests share. The global setup (runner process) captures the
// engine's stderr and exit into files in a folder; the fixtures (worker processes) read them, so a test whose
// engine has exited or stopped responding fails with a message naming it, its exit code/signal and its last
// stderr lines, instead of a bare "Disconnected" or fixture timeout.
//
// Files in the folder (ui/test-results/shared-engine for the shared engine; CI uploads ui/test-results):
//   engine.json          { pid }                         written when the engine starts
//   engine-stderr.log    everything the engine wrote to stderr
//   engine-exit.json     { code, signal, lastStderr }    written when the engine exits
//   engine-hang.json     { pid, cause }                  written when the engine first stops responding
//   engine-backtrace.txt gdb "thread apply all bt" of the hung engine (captureRequestedBacktrace, run by the global
//                        teardown after the tests, so it never eats into a test's time budget)
//   engine-backtrace-failed.txt  gdb's output when it could not attach (no backtrace)
import { type ChildProcess, execFile } from "node:child_process";
import { appendFileSync, existsSync, mkdirSync, readFileSync, writeFileSync } from "node:fs";
import { join } from "node:path";
import { createInterface } from "node:readline";

/** How many stderr lines a failure message shows (and the in-memory ring buffer keeps). */
export const STDERR_TAIL_LINES = 40;
const RING_LINES = 200;

const infoFile = (dir: string): string => join(dir, "engine.json");
const stderrFile = (dir: string): string => join(dir, "engine-stderr.log");
const exitFile = (dir: string): string => join(dir, "engine-exit.json");
const hangFile = (dir: string): string => join(dir, "engine-hang.json");
const backtraceFile = (dir: string): string => join(dir, "engine-backtrace.txt");
const backtraceFailedFile = (dir: string): string => join(dir, "engine-backtrace-failed.txt");

/** The engine's stderr can still drain after its exit while a test removes the folder: never throw from a handler. */
function writeQuietly(write: () => void): void {
  try {
    write();
  } catch {
    // The folder is gone (test cleanup); the line is still in the ring buffer and the test log.
  }
}

export interface EngineExit {
  code: number | null;
  signal: string | null;
}

/** Keeps the last stderr lines of an engine in memory and in `dir`, and records its exit there. */
export class EngineMonitor {
  private readonly ring: string[] = [];

  constructor(
    engine: ChildProcess,
    readonly dir: string,
    { echo = true }: { echo?: boolean } = {},
  ) {
    mkdirSync(dir, { recursive: true });
    writeFileSync(infoFile(dir), JSON.stringify({ pid: engine.pid ?? null }));
    writeFileSync(stderrFile(dir), "");
    if (engine.stderr === null) throw new Error("vibe-engine stderr is not piped");
    createInterface({ input: engine.stderr }).on("line", (line) => {
      // Keep the engine's output in the test log, as when stderr was inherited.
      if (echo) process.stderr.write(`${line}\n`);
      this.ring.push(line);
      if (this.ring.length > RING_LINES) this.ring.shift();
      writeQuietly(() => appendFileSync(stderrFile(dir), `${line}\n`));
    });
    engine.once("exit", (code, signal) => {
      const exit: EngineExit & { lastStderr: string[] } = { code, signal, lastStderr: this.tail() };
      writeQuietly(() => writeFileSync(exitFile(dir), JSON.stringify(exit, null, 2)));
    });
  }

  /** The last `count` stderr lines seen so far. */
  tail(count = STDERR_TAIL_LINES): string[] {
    return this.ring.slice(-count);
  }
}

/** The recorded exit of the engine monitored in `dir`, if it has exited. */
export function engineExit(dir: string): EngineExit | undefined {
  if (!existsSync(exitFile(dir))) return undefined;
  const { code, signal } = JSON.parse(readFileSync(exitFile(dir), "utf8")) as EngineExit;
  return { code, signal };
}

/** Waits up to `ms` for the engine's exit to be recorded (a refused connection can arrive before the exit event). */
export async function waitForEngineExit(dir: string, ms: number): Promise<EngineExit | undefined> {
  const deadline = Date.now() + ms;
  for (;;) {
    const exit = engineExit(dir);
    if (exit !== undefined || Date.now() >= deadline) return exit;
    await new Promise((resolve) => setTimeout(resolve, 100));
  }
}

function enginePid(dir: string): number | undefined {
  if (!existsSync(infoFile(dir))) return undefined;
  const { pid } = JSON.parse(readFileSync(infoFile(dir), "utf8")) as { pid: number | null };
  return pid ?? undefined;
}

function stderrTail(dir: string, count = STDERR_TAIL_LINES): string[] {
  if (!existsSync(stderrFile(dir))) return [];
  const lines = readFileSync(stderrFile(dir), "utf8").split("\n");
  if (lines.at(-1) === "") lines.pop();
  return lines.slice(-count);
}

function formatTail(lines: readonly string[]): string {
  if (lines.length === 0) return "last stderr lines: (none)";
  return `last stderr lines:\n${lines.map((line) => `  | ${line}`).join("\n")}`;
}

/** "exited with signal SIGSEGV" / "exited with code 1". */
export function describeExit(exit: EngineExit): string {
  return exit.signal !== null ? `exited with signal ${exit.signal}` : `exited with code ${String(exit.code)}`;
}

/** The failure message for an engine that has exited, or undefined while it runs. */
export function exitedMessage(label: string, dir: string): string | undefined {
  const exit = engineExit(dir);
  if (exit === undefined) return undefined;
  return `${label} ${describeExit(exit)}; ${formatTail(stderrTail(dir))}`;
}

/**
 * Runs gdb on the engine `pid` once: thread backtraces into engine-backtrace.txt; returns the file, or undefined when
 * gdb could not attach (its output then goes to engine-backtrace-failed.txt). gdb exits 0 even when ptrace fails
 * ("Could not attach to process"), so only output that lists threads counts as a backtrace.
 */
export async function captureBacktrace(
  dir: string,
  pid: number,
  timeoutMs = 120_000,
): Promise<string | undefined> {
  const file = backtraceFile(dir);
  if (existsSync(file)) return file;
  const gdbArgs = [
    "-p",
    String(pid),
    "-batch",
    "-nx",
    "-ex",
    "set pagination off",
    "-ex",
    "thread apply all bt",
  ];
  const failures: string[] = [];
  const run = (command: string, args: string[]): Promise<string | undefined> =>
    new Promise((resolve) => {
      execFile(
        command,
        args,
        { timeout: timeoutMs, maxBuffer: 64 * 1024 * 1024 },
        (error, stdout, stderr) => {
          const out = `${stdout}${stderr}`;
          if (out.includes("Thread ")) {
            resolve(out);
            return;
          }
          failures.push(
            `$ ${command} ${args.join(" ")}\n${error !== null ? `${error.message}\n` : ""}${out}`,
          );
          resolve(undefined);
        },
      );
    });
  // Attaching to a process that is not our descendant needs ptrace rights (Yama ptrace_scope 1 on CI runners):
  // try sudo -n when not root.
  let out = await run("gdb", gdbArgs);
  if (out === undefined && process.getuid?.() !== 0) out = await run("sudo", ["-n", "gdb", ...gdbArgs]);
  if (out === undefined) {
    writeQuietly(() => writeFileSync(backtraceFailedFile(dir), failures.join("\n")));
    return undefined;
  }
  writeFileSync(file, out);
  return file;
}

/**
 * If a test found the engine monitored in `dir` hung (engine-hang.json) and it still runs, captures its thread
 * backtraces (captureBacktrace). Returns the backtrace file, or undefined (no hang, engine gone, gdb cannot attach).
 */
export async function captureRequestedBacktrace(
  dir: string,
  timeoutMs?: number,
): Promise<string | undefined> {
  if (!existsSync(hangFile(dir))) return undefined;
  const { pid } = JSON.parse(readFileSync(hangFile(dir), "utf8")) as { pid: number };
  if (!isRunning(pid)) return undefined;
  return captureBacktrace(dir, pid, timeoutMs);
}

function isRunning(pid: number): boolean {
  try {
    process.kill(pid, 0);
    return true;
  } catch {
    return false;
  }
}

/**
 * Explains why talking to the engine monitored in `dir` failed with `cause` (a timeout or a lost connection): it
 * exited (code/signal), or it still runs but stopped responding. A hang is recorded in engine-hang.json; its thread
 * backtraces are captured later (captureRequestedBacktrace, after the tests), so this returns within about 2 s.
 * Always includes the last stderr lines.
 */
export async function explainEngineFailure(label: string, dir: string, cause: string): Promise<string> {
  const exit = await waitForEngineExit(dir, 2_000);
  if (exit !== undefined) return `${label} ${describeExit(exit)} (${cause}); ${formatTail(stderrTail(dir))}`;
  const pid = enginePid(dir);
  let message = `${label} stopped responding (${cause})`;
  if (pid !== undefined && isRunning(pid)) {
    message = `${label} (pid ${String(pid)}) is still running but stopped responding (${cause})`;
    if (!existsSync(hangFile(dir)))
      writeQuietly(() => writeFileSync(hangFile(dir), JSON.stringify({ pid, cause })));
    message += `; its thread backtraces are requested (gdb, after the tests) into ${backtraceFile(dir)}`;
  }
  return `${message}; ${formatTail(stderrTail(dir))}`;
}

/** The failure message for an engine that answered a request with an error (it runs and responds: no backtrace). */
export function rejectedMessage(label: string, dir: string, cause: string): string {
  return `${label} rejected the request (${cause}); ${formatTail(stderrTail(dir))}`;
}
