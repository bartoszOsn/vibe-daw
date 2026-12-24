// Typed JSON-RPC 2.0 client for the engine's WebSocket server (ADR-018). Method names, params and
// results come from the generated command schema (@vibe-daw/schema), so a call with a wrong method,
// param or result shape does not compile. Works in the browser and in Node 22 (global WebSocket),
// which the Playwright tests use to act like the AI agent.
import type {
  CommandName,
  CommandParams,
  CommandResult,
  NotificationName,
  NotificationParams,
} from "@vibe-daw/schema";

export type ConnectionStatus = "connecting" | "open" | "closed";

/** Error returned by the engine (JSON-RPC error object) or raised by the transport. */
export class RpcError extends Error {
  /** JSON-RPC error code (e.g. -32001 no_project), or 0 for transport errors. */
  readonly code: number;
  /** Dispatcher error code from error.data.code (e.g. "no_project"), if any. */
  readonly engineCode: string | undefined;
  readonly data: unknown;

  constructor(code: number, message: string, data?: unknown) {
    super(message);
    this.name = "RpcError";
    this.code = code;
    this.data = data;
    const dataCode = isRecord(data) ? data["code"] : undefined;
    this.engineCode = typeof dataCode === "string" ? dataCode : undefined;
  }
}

/** True if a command failed because its device or track no longer exists (e.g. an agent deleted it meanwhile). */
export function isTargetGone(reason: unknown): boolean {
  return (
    reason instanceof RpcError &&
    (reason.engineCode === "device_not_found" || reason.engineCode === "track_not_found")
  );
}

/** Transport error (code 0) raised when a call gets no response within its timeout. */
export class RpcTimeoutError extends RpcError {
  constructor(method: string, timeoutMs: number) {
    super(0, `${method} timed out after ${String(timeoutMs)} ms`);
    this.name = "RpcTimeoutError";
  }
}

export interface EngineClientOptions {
  /** Reconnect with exponential backoff after the connection drops (default true). */
  reconnect?: boolean;
  /** First reconnect delay in ms (default 250); doubles up to maxReconnectDelayMs. */
  initialReconnectDelayMs?: number;
  /** Upper bound for the reconnect delay in ms (default 5000). */
  maxReconnectDelayMs?: number;
  /** Default timeout for call() in ms (default 30000); 0 disables it. */
  callTimeoutMs?: number;
  /** WebSocket implementation; defaults to globalThis.WebSocket. */
  webSocket?: typeof WebSocket;
}

type NotificationHandler<N extends NotificationName> = (params: NotificationParams<N>) => void;
type AnyNotificationHandler = (params: unknown) => void;

export interface CallOptions {
  /** Timeout for this call in ms; overrides EngineClientOptions.callTimeoutMs. 0 disables it. */
  timeoutMs?: number;
}

interface PendingCall {
  resolve: (result: unknown) => void;
  reject: (error: RpcError) => void;
}

function isRecord(value: unknown): value is Record<string, unknown> {
  return typeof value === "object" && value !== null && !Array.isArray(value);
}

export class EngineClient {
  readonly url: string;
  private readonly options: Required<Omit<EngineClientOptions, "webSocket">>;
  private readonly WebSocketImpl: typeof WebSocket;
  private socket: WebSocket | undefined;
  private status: ConnectionStatus = "closed";
  private nextId = 1;
  private readonly pending = new Map<number, PendingCall>();
  private readonly statusListeners = new Set<(status: ConnectionStatus) => void>();
  private readonly notificationHandlers = new Map<string, Set<AnyNotificationHandler>>();
  private reconnectDelayMs: number;
  private reconnectTimer: ReturnType<typeof setTimeout> | undefined;
  private stopped = true;

  constructor(url: string, options: EngineClientOptions = {}) {
    this.url = url;
    this.options = {
      reconnect: options.reconnect ?? true,
      initialReconnectDelayMs: options.initialReconnectDelayMs ?? 250,
      maxReconnectDelayMs: options.maxReconnectDelayMs ?? 5000,
      callTimeoutMs: options.callTimeoutMs ?? 30_000,
    };
    const impl = options.webSocket ?? globalThis.WebSocket;
    if (impl === undefined) throw new Error("EngineClient: no WebSocket implementation available");
    this.WebSocketImpl = impl;
    this.reconnectDelayMs = this.options.initialReconnectDelayMs;
  }

  get connectionStatus(): ConnectionStatus {
    return this.status;
  }

  /** Opens the connection (and keeps reconnecting if enabled) until close() is called. */
  start(): void {
    if (!this.stopped) return;
    this.stopped = false;
    this.open();
  }

  /** Resolves once the connection is open; rejects if it closes first (only useful without reconnect). */
  connect(): Promise<void> {
    this.start();
    if (this.status === "open") return Promise.resolve();
    return new Promise((resolve, reject) => {
      const unsubscribe = this.onStatus((status) => {
        if (status === "open") {
          unsubscribe();
          resolve();
        } else if (status === "closed" && !this.options.reconnect) {
          unsubscribe();
          reject(new RpcError(0, `cannot connect to ${this.url}`));
        }
      });
    });
  }

  /** Closes the connection for good and rejects all pending calls. */
  close(): void {
    this.stopped = true;
    if (this.reconnectTimer !== undefined) clearTimeout(this.reconnectTimer);
    this.reconnectTimer = undefined;
    const socket = this.socket;
    this.socket = undefined;
    socket?.close();
    this.failPending("connection closed");
    this.setStatus("closed");
  }

  onStatus(listener: (status: ConnectionStatus) => void): () => void {
    this.statusListeners.add(listener);
    return () => this.statusListeners.delete(listener);
  }

  onNotification<N extends NotificationName>(name: N, handler: NotificationHandler<N>): () => void {
    let handlers = this.notificationHandlers.get(name);
    if (handlers === undefined) {
      handlers = new Set();
      this.notificationHandlers.set(name, handlers);
    }
    // The engine sends params matching the notification schema for this name.
    const untyped = handler as AnyNotificationHandler;
    handlers.add(untyped);
    return () => handlers.delete(untyped);
  }

  /**
   * Calls an engine command. Rejects with RpcError on an engine error, a lost connection, or when no
   * response arrives within the timeout (RpcTimeoutError).
   */
  call<N extends CommandName>(
    method: N,
    params: CommandParams<N>,
    callOptions: CallOptions = {},
  ): Promise<CommandResult<N>> {
    const socket = this.socket;
    if (socket === undefined || this.status !== "open") {
      return Promise.reject(new RpcError(0, `not connected to the engine (${method})`));
    }
    const id = this.nextId++;
    const timeoutMs = callOptions.timeoutMs ?? this.options.callTimeoutMs;
    return new Promise<CommandResult<N>>((resolve, reject) => {
      let timer: ReturnType<typeof setTimeout> | undefined;
      const settle = (): void => {
        if (timer !== undefined) clearTimeout(timer);
        this.pending.delete(id);
      };
      this.pending.set(id, {
        // The engine validates results against the command schema before sending them.
        resolve: (result) => {
          settle();
          resolve(result as CommandResult<N>);
        },
        reject: (error) => {
          settle();
          reject(error);
        },
      });
      if (timeoutMs > 0) {
        timer = setTimeout(() => {
          timer = undefined;
          this.pending.delete(id);
          reject(new RpcTimeoutError(method, timeoutMs));
        }, timeoutMs);
      }
      try {
        socket.send(JSON.stringify({ jsonrpc: "2.0", id, method, params }));
      } catch (error) {
        settle();
        reject(new RpcError(0, `send failed: ${String(error)}`));
      }
    });
  }

  private open(): void {
    this.setStatus("connecting");
    let socket: WebSocket;
    try {
      socket = new this.WebSocketImpl(this.url);
    } catch {
      this.handleClose();
      return;
    }
    this.socket = socket;
    socket.onopen = () => {
      if (this.socket !== socket) return;
      this.reconnectDelayMs = this.options.initialReconnectDelayMs;
      this.setStatus("open");
    };
    socket.onmessage = (event: MessageEvent) => {
      if (this.socket !== socket) return;
      if (typeof event.data === "string") this.handleMessage(event.data);
    };
    socket.onclose = () => {
      if (this.socket !== socket) return;
      this.socket = undefined;
      this.handleClose();
    };
    // An error is always followed by close; nothing else to do here.
    socket.onerror = () => undefined;
  }

  private handleClose(): void {
    this.failPending("connection lost");
    this.setStatus("closed");
    if (this.stopped || !this.options.reconnect) return;
    const delay = this.reconnectDelayMs;
    this.reconnectDelayMs = Math.min(this.reconnectDelayMs * 2, this.options.maxReconnectDelayMs);
    this.reconnectTimer = setTimeout(() => {
      this.reconnectTimer = undefined;
      if (!this.stopped) this.open();
    }, delay);
  }

  private handleMessage(text: string): void {
    let message: unknown;
    try {
      message = JSON.parse(text);
    } catch {
      return;
    }
    if (!isRecord(message)) return;

    if (typeof message["method"] === "string" && !("id" in message)) {
      const handlers = this.notificationHandlers.get(message["method"]);
      if (handlers !== undefined) for (const handler of [...handlers]) handler(message["params"]);
      return;
    }

    const id = message["id"];
    if (typeof id !== "number") return;
    const call = this.pending.get(id);
    if (call === undefined) return;
    this.pending.delete(id);

    const error = message["error"];
    if (isRecord(error)) {
      const code = typeof error["code"] === "number" ? error["code"] : -32603;
      const text = typeof error["message"] === "string" ? error["message"] : "engine error";
      call.reject(new RpcError(code, text, error["data"]));
    } else {
      call.resolve(message["result"]);
    }
  }

  private failPending(reason: string): void {
    const calls = [...this.pending.values()];
    this.pending.clear();
    for (const call of calls) call.reject(new RpcError(0, reason));
  }

  private setStatus(status: ConnectionStatus): void {
    if (this.status === status) return;
    this.status = status;
    for (const listener of [...this.statusListeners]) listener(status);
  }
}
