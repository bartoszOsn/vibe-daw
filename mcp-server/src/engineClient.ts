// Typed JSON-RPC 2.0 client for the engine's localhost WebSocket server (ADR-018), Node side.
//
// The connection is opened lazily on the first call and reopened on the next call after it was lost, so
// the MCP server can start (and list its tools) before the engine runs. Requests are never retried: a
// request whose connection drops fails with EngineConnectionError and the caller decides what to do.
import WebSocket from "ws";
import type { CommandName, CommandParams, CommandResult } from "@vibe-daw/schema";

export const DEFAULT_ENGINE_URL = "ws://127.0.0.1:7653";

/**
 * Access level of the engine connection (T-024). The engine enforces it: on a `read` connection every
 * command with `mutates: true` fails with `permission_denied`.
 */
export type EngineAccess = "full" | "read";

/**
 * The URL to connect with for an access level: `read` sets the query parameter `access=read` (replacing
 * any `access` already in the URL, so read-only can never be widened by the URL); `full` leaves the URL
 * as given (the engine's default is full access).
 */
export function engineUrlForAccess(url: string, access: EngineAccess): string {
  if (access === "full") return url;
  let parsed: URL;
  try {
    parsed = new URL(url);
  } catch {
    throw new Error(`invalid engine URL: ${url}`);
  }
  parsed.searchParams.set("access", "read");
  return parsed.toString();
}

/** The engine answered with a JSON-RPC error object. */
export class EngineRpcError extends Error {
  /** JSON-RPC error code (-32xxx, see ADR-018). */
  readonly rpcCode: number;
  /** `error.data` as sent by the engine (usually `{code: "<dispatcher code>", ...}`). */
  readonly data: unknown;

  constructor(rpcCode: number, message: string, data: unknown) {
    super(message);
    this.name = "EngineRpcError";
    this.rpcCode = rpcCode;
    this.data = data;
  }

  /** Dispatcher error code (`error.data.code`, e.g. "track_not_found"), if the engine sent one. */
  get code(): string | undefined {
    if (typeof this.data === "object" && this.data !== null && "code" in this.data) {
      const code = this.data.code;
      return typeof code === "string" ? code : undefined;
    }
    return undefined;
  }
}

/** The engine could not be reached, or the connection was lost before a response arrived. */
export class EngineConnectionError extends Error {
  constructor(message: string) {
    super(message);
    this.name = "EngineConnectionError";
  }
}

/** How long a call waited in this server and then ran in the engine (T-209). */
export interface CallTimes {
  waitedMs: number;
  ranMs: number;
}

/** The engine accepted the request but did not answer within the request timeout. */
export class EngineTimeoutError extends EngineConnectionError {
  constructor(
    message: string,
    readonly data?: CallTimes,
  ) {
    super(message);
    this.name = "EngineTimeoutError";
  }
}

/** The call was never sent, because the engine did not finish the one before it (T-209). */
export class EngineBusyError extends EngineConnectionError {
  constructor(
    message: string,
    readonly data: CallTimes,
  ) {
    super(message);
    this.name = "EngineBusyError";
  }
}

/** The call was never sent, because the project change it was sent after did not take place (T-209). */
export class NotSentError extends EngineConnectionError {
  constructor(
    message: string,
    readonly data: CallTimes,
  ) {
    super(message);
    this.name = "NotSentError";
  }
}

/** The engine process started by this MCP server (--spawn-engine) has exited. */
export class EngineExitedError extends EngineConnectionError {
  readonly exitCode: number | null;
  readonly signal: string | null;

  constructor(message: string, exitCode: number | null, signal: string | null) {
    super(message);
    this.name = "EngineExitedError";
    this.exitCode = exitCode;
    this.signal = signal;
  }
}

/**
 * Default time limit for one engine request. Kept below the MCP SDK client's default request timeout
 * (60 s), so the model sees an `engine_timeout` tool error instead of a client-side protocol timeout.
 */
export const DEFAULT_REQUEST_TIMEOUT_MS = 55_000;

export interface RequestOptions {
  /** Wait for the answer without a limit; only a lost connection ends the request early (T-209). */
  noTimeLimit?: boolean;
  /** Called when the request has been handed to the connection. */
  onSent?: () => void;
}

/** The part of EngineClient the server needs (lets tests substitute a fake). */
export interface CommandTransport {
  request(method: string, params: unknown, options?: RequestOptions): Promise<unknown>;
}

export interface EngineClientOptions {
  /** WebSocket URL of the engine, e.g. ws://127.0.0.1:7653. */
  url: string;
  /** Access level requested when connecting (default "full"). */
  access?: EngineAccess;
  /** Time limit for opening the connection (ms). Default 5000. */
  connectTimeoutMs?: number;
  /** Time limit for one request (ms). Default DEFAULT_REQUEST_TIMEOUT_MS (55000). */
  requestTimeoutMs?: number;
}

function toBuffers(data: ArrayBuffer | Buffer[]): Buffer[] {
  return Array.isArray(data) ? data : [Buffer.from(data)];
}

type NotificationListener = (method: string, params: unknown) => void;

interface Pending {
  resolve: (value: unknown) => void;
  reject: (error: Error) => void;
  timer: NodeJS.Timeout | undefined;
}

export class EngineClient implements CommandTransport {
  /** The URL actually connected to (includes `?access=read` for read access). */
  readonly url: string;
  readonly access: EngineAccess;
  private readonly connectTimeoutMs: number;
  private readonly requestTimeoutMs: number;
  private socket: WebSocket | undefined;
  private connecting: Promise<WebSocket> | undefined;
  private nextId = 1;
  private readonly pending = new Map<number, Pending>();
  private readonly listeners = new Set<NotificationListener>();
  private closed = false;

  constructor(options: EngineClientOptions) {
    this.access = options.access ?? "full";
    this.url = engineUrlForAccess(options.url, this.access);
    this.connectTimeoutMs = options.connectTimeoutMs ?? 5000;
    this.requestTimeoutMs = options.requestTimeoutMs ?? DEFAULT_REQUEST_TIMEOUT_MS;
  }

  /** Typed call of an engine command. */
  call<N extends CommandName>(method: N, params: CommandParams<N>): Promise<CommandResult<N>> {
    return this.request(method, params) as Promise<CommandResult<N>>;
  }

  /** Untyped call (method name and params checked only by the engine). */
  async request(method: string, params: unknown, options: RequestOptions = {}): Promise<unknown> {
    if (this.closed) throw new EngineConnectionError("engine client is closed");
    const socket = await this.connect();
    const id = this.nextId++;
    return new Promise<unknown>((resolve, reject) => {
      const onTimeout = (): void => {
        this.pending.delete(id);
        reject(new EngineTimeoutError(`engine did not answer ${method} within ${this.requestTimeoutMs} ms`));
      };
      const timer = options.noTimeLimit === true ? undefined : setTimeout(onTimeout, this.requestTimeoutMs);
      this.pending.set(id, { resolve, reject, timer });
      socket.send(JSON.stringify({ jsonrpc: "2.0", id, method, params }), (error) => {
        if (error) this.settle(id, undefined, new EngineConnectionError(`sending ${method} failed: ${error.message}`));
      });
      options.onSent?.();
    });
  }

  /** Subscribes to engine notifications (e.g. project.changed). Returns an unsubscribe function. */
  onNotification(listener: NotificationListener): () => void {
    this.listeners.add(listener);
    return () => this.listeners.delete(listener);
  }

  close(): void {
    this.closed = true;
    this.socket?.close();
    this.socket = undefined;
    this.failAll(new EngineConnectionError("engine client is closed"));
  }

  private connect(): Promise<WebSocket> {
    if (this.socket?.readyState === WebSocket.OPEN) return Promise.resolve(this.socket);
    this.connecting ??= this.open().finally(() => {
      this.connecting = undefined;
    });
    return this.connecting;
  }

  private open(): Promise<WebSocket> {
    return new Promise<WebSocket>((resolve, reject) => {
      const socket = new WebSocket(this.url, { handshakeTimeout: this.connectTimeoutMs });
      const unreachable = (detail: string): EngineConnectionError =>
        new EngineConnectionError(
          `cannot connect to the Vibe DAW engine at ${this.url} (${detail}). ` +
            "Start the engine (vibe-engine --headless or the desktop app) or set VIBE_ENGINE_URL / --engine-url.",
        );
      let opened = false;
      socket.on("open", () => {
        opened = true;
        this.socket = socket;
        resolve(socket);
      });
      socket.on("message", (data: WebSocket.RawData) => {
        this.onMessage(Buffer.isBuffer(data) ? data.toString("utf8") : Buffer.concat(toBuffers(data)).toString("utf8"));
      });
      socket.on("error", (error) => {
        if (!opened) reject(unreachable(error.message));
      });
      socket.on("close", (code, reason) => {
        if (!opened) {
          reject(unreachable(`closed with code ${code}`));
          return;
        }
        if (this.socket === socket) this.socket = undefined;
        const why = reason.length > 0 ? `${code} ${reason.toString()}` : String(code);
        this.failAll(new EngineConnectionError(`connection to the engine was lost (${why})`));
      });
    });
  }

  private onMessage(text: string): void {
    let message: unknown;
    try {
      message = JSON.parse(text);
    } catch {
      return; // The engine only sends JSON; ignore anything else.
    }
    if (typeof message !== "object" || message === null) return;
    const m = message as { id?: unknown; method?: unknown; params?: unknown; result?: unknown; error?: unknown };
    if (typeof m.method === "string" && m.id === undefined) {
      for (const listener of this.listeners) listener(m.method, m.params);
      return;
    }
    if (typeof m.id !== "number") return;
    if (m.error !== undefined) {
      const e = (typeof m.error === "object" && m.error !== null ? m.error : {}) as {
        code?: unknown;
        message?: unknown;
        data?: unknown;
      };
      const code = typeof e.code === "number" ? e.code : -32603;
      const msg = typeof e.message === "string" ? e.message : "engine error";
      this.settle(m.id, undefined, new EngineRpcError(code, msg, e.data));
    } else {
      this.settle(m.id, m.result, undefined);
    }
  }

  private settle(id: number, result: unknown, error: Error | undefined): void {
    const pending = this.pending.get(id);
    if (!pending) return;
    this.pending.delete(id);
    clearTimeout(pending.timer);
    if (error) pending.reject(error);
    else pending.resolve(result);
  }

  private failAll(error: Error): void {
    for (const [id] of this.pending) this.settle(id, undefined, error);
  }
}
