// --spawn-engine: the MCP server starts its own headless engine and owns its lifetime.
//
// Lifetime: the engine runs with --exit-on-stdin-eof and a stdin pipe held by this process, so it stops
// even when this process is killed with SIGKILL (the OS closes the pipe). On Windows it ends together with this process,
// however that ended: Node puts it into a job object that the system closes with its owner, so there only close() leaves
// it the time for a clean shutdown. close() ends that pipe itself and waits
// until the engine has exited: a clean shutdown writes a last recovery copy of unsaved work (T-086) and the settings,
// and nobody may find it still writing after this server is gone. Never send a signal on top: the engine takes a
// second request as "quit at once", and on Windows a signal ends it without any shutdown (T-191).
//
// Crashes: if the engine exits while the server runs, the next tool call reports `engine_exited` (exit
// code / signal) and starts a new engine in the same call, so the call after that works again. A request
// that was in flight when the engine died is reported as `engine_exited` too; then the next call restarts
// the engine without another error. Concurrent calls that arrive while the engine is down share one
// restart (and its result), so exactly one new engine is spawned.
import { spawn, type ChildProcess } from "node:child_process";
import { createInterface } from "node:readline";
import {
  EngineClient,
  EngineConnectionError,
  EngineExitedError,
  EngineTimeoutError,
  type CommandTransport,
  type EngineAccess,
  type RequestOptions,
} from "./engineClient.js";

const ENGINE_STARTUP_TIMEOUT_MS = 60_000;
/** After a lost connection, how long to wait for the engine's exit event before reporting a plain loss. */
const EXIT_GRACE_MS = 1_000;
/**
 * How long close() waits for the engine's clean shutdown (normally below 0.2 s) before it kills a stuck engine. Longer
 * than MCP clients wait for this server (the SDK kills it after 4 s), so this limit does not cut off a slow last recovery
 * copy while a client waits. When the client kills this server first, the engine finishes on its own, except on Windows,
 * where it ends with the server (see above).
 */
const ENGINE_STOP_TIMEOUT_MS = 10_000;
/** Start of the log message when close() had to kill the engine; the test helpers look for it. */
export const ENGINE_KILLED_LOG = "the engine did not stop within";

interface ExitInfo {
  code: number | null;
  signal: string | null;
}

interface StartedEngine {
  url: string;
  child: ChildProcess;
  exited: Promise<ExitInfo>;
}

function describeExit(exit: ExitInfo): string {
  return exit.signal !== null ? `signal ${exit.signal}` : `exit code ${exit.code}`;
}

/** Starts a headless engine on an ephemeral port and resolves when it prints VIBE_RPC_PORT=<n>. */
function startEngine(path: string, log: (message: string) => void): Promise<StartedEngine> {
  return new Promise((resolve, reject) => {
    // stdin is a pipe the engine watches for EOF (--exit-on-stdin-eof); we never write to it.
    const child = spawn(path, ["--headless", "--port", "0", "--exit-on-stdin-eof"], {
      stdio: ["pipe", "pipe", "pipe"],
    });
    child.stdin.on("error", () => {
      // EPIPE after the engine exited; the exit is handled through the "exit" event.
    });
    let settled = false;
    const fail = (message: string): void => {
      if (settled) return;
      settled = true;
      clearTimeout(timer);
      child.kill();
      reject(new Error(message));
    };
    const timer = setTimeout(() => {
      fail(`engine ${path} did not print VIBE_RPC_PORT within ${ENGINE_STARTUP_TIMEOUT_MS / 1000} s`);
    }, ENGINE_STARTUP_TIMEOUT_MS);
    const exited = new Promise<ExitInfo>((resolveExit) => {
      child.on("exit", (code, signal) => {
        if (!settled) fail(`engine ${path} exited before listening (code ${code}, signal ${signal})`);
        else log(`engine exited (code ${code}, signal ${signal})`);
        resolveExit({ code, signal });
      });
    });
    child.on("error", (error) => {
      fail(`cannot start engine ${path}: ${error.message}`);
    });
    // Engine output must never reach stdout (the MCP channel): forward it to stderr.
    child.stderr.on("data", (chunk: Buffer) => {
      process.stderr.write(chunk);
    });
    createInterface({ input: child.stdout }).on("line", (line) => {
      process.stderr.write(`[engine] ${line}\n`);
      const match = /^VIBE_RPC_PORT=(\d+)\s*$/.exec(line);
      if (match && !settled) {
        settled = true;
        clearTimeout(timer);
        resolve({ url: `ws://127.0.0.1:${match[1]}`, child, exited });
      }
    });
  });
}

function timeout(ms: number): Promise<undefined> {
  return new Promise((resolve) =>
    setTimeout(() => {
      resolve(undefined);
    }, ms).unref(),
  );
}

export class SpawnedEngine implements CommandTransport {
  private readonly path: string;
  private readonly log: (message: string) => void;
  private readonly access: EngineAccess;
  private current: (StartedEngine & { client: EngineClient }) | undefined;
  /** Set when the current engine exited; `reported` = a tool call already returned engine_exited for it. */
  private exit: (ExitInfo & { reported: boolean }) | undefined;
  /** The restart in progress; concurrent calls after a crash share it so only one engine is spawned. */
  private restarting: Promise<void> | undefined;
  private closed = false;

  constructor(path: string, log: (message: string) => void, access: EngineAccess = "full") {
    this.path = path;
    this.log = log;
    this.access = access;
  }

  get url(): string | undefined {
    return this.current?.url;
  }

  /** Starts the engine (initial start and restarts). */
  async start(): Promise<void> {
    const started = await startEngine(this.path, this.log);
    if (this.isClosed()) {
      // close() ran while the engine was starting: do not leave it running.
      started.child.stdin?.end();
      await started.exited;
      throw new EngineConnectionError("engine client is closed");
    }
    const current = { ...started, client: new EngineClient({ url: started.url, access: this.access }) };
    this.current = current;
    this.exit = undefined;
    this.log(`started engine ${this.path} (pid ${started.child.pid}) at ${started.url}`);
    void started.exited.then((info) => {
      if (this.current !== current) return;
      current.client.close();
      this.exit = { ...info, reported: false };
    });
  }

  async request(method: string, params: unknown, options?: RequestOptions): Promise<unknown> {
    if (this.isClosed()) throw new EngineConnectionError("engine client is closed");
    if (this.exit) {
      this.restarting ??= this.restartAfterExit().finally(() => {
        this.restarting = undefined;
      });
      await this.restarting;
    }
    const current = this.current;
    if (!current) throw new EngineConnectionError("the engine is not running");
    try {
      return await current.client.request(method, params, options);
    } catch (error) {
      if (!(error instanceof EngineConnectionError) || error instanceof EngineTimeoutError || this.isClosed())
        throw error;
      const exit = await Promise.race([current.exited, timeout(EXIT_GRACE_MS)]);
      if (!exit) throw error;
      if (this.exit) this.exit.reported = true;
      throw new EngineExitedError(
        `the engine process exited (${describeExit(exit)}) while handling ${method}; its unsaved project ` +
          "state is lost. The next call starts a new engine with an empty project.",
        exit.code,
        exit.signal,
      );
    }
  }

  /** Restarts the engine; throws engine_exited unless the exit was already reported. */
  private async restartAfterExit(): Promise<void> {
    const exit = this.exit;
    if (!exit) return;
    let restart: string;
    try {
      await this.start();
      if (exit.reported) return;
      restart = "A new engine with an empty project was started; retry the call.";
    } catch (error) {
      this.exit = { ...exit, reported: true };
      restart = `Restarting it failed (${error instanceof Error ? error.message : String(error)}); the next call tries again.`;
    }
    throw new EngineExitedError(
      `the engine process exited (${describeExit(exit)}); its unsaved project state is lost. ${restart}`,
      exit.code,
      exit.signal,
    );
  }

  // A method, not a property read, because close() may run while request() awaits.
  private isClosed(): boolean {
    return this.closed;
  }

  /**
   * Last resort for process "exit" handlers (synchronous). Does nothing after close(), which has stopped the engine.
   */
  kill(): void {
    if (!this.closed) this.current?.child.kill();
  }

  /** Shuts the engine down cleanly; resolves when it has exited. */
  async close(): Promise<void> {
    this.closed = true;
    const current = this.current;
    current?.client.close();
    current?.child.stdin?.end();
    // A restart in progress stops its new engine itself (see start()).
    const stopped = Promise.allSettled([current?.exited, this.restarting]).then(() => true);
    if (await Promise.race([stopped, timeout(ENGINE_STOP_TIMEOUT_MS)])) return;
    this.log(`${ENGINE_KILLED_LOG} ${ENGINE_STOP_TIMEOUT_MS / 1000} s; killing it`);
    current?.child.kill("SIGKILL");
  }
}
