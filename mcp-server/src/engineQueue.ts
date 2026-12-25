// T-209: long renders of one agent go to the engine one after another.
//
// The engine runs them one at a time and answers little else meanwhile. An agent that sends four analyses at once would
// use up the time limit of the last one while the first three run. So this server keeps them in a queue: the next one is
// sent when the engine has answered the one before, and its time limit starts when it is sent. After a timeout the
// engine is still busy, so the queue waits for the late answer.
//
// All other calls go to the engine at once, also while calls wait here. A call that waited therefore sees the changes
// sent in the meantime; its result says so (`note`). See docs/decisions/T-209.md.
import type { JsonSchema } from "@vibe-daw/schema";
import {
  DEFAULT_REQUEST_TIMEOUT_MS,
  EngineBusyError,
  EngineConnectionError,
  EngineExitedError,
  EngineTimeoutError,
  type CommandTransport,
} from "./engineClient.js";
import { asObject } from "./shortResults.js";

/** The commands that render audio, and with it can take many seconds. */
export const QUEUED_COMMANDS: ReadonlySet<string> = new Set([
  "analysis.analyze",
  "analysis.audition",
  "export.audio",
  "project.render",
]);

/** Those that write a file, also if nobody waits for the answer any more. */
const WRITES_FILE: ReadonlySet<string> = new Set(["export.audio", "project.render"]);

export interface QueueLimits {
  /** Time limit of a queued call from the moment it is sent (ms). */
  runMs: number;
  /**
   * How long a call waits while the queue does not move, because the engine does not answer the call before (ms). Far
   * above runMs, because an engine that is only slow still answers; the limit is for one that hangs.
   */
  stuckMs: number;
  /** Time between two progress messages of a call (ms). */
  progressMs: number;
}

export const DEFAULT_QUEUE_LIMITS: QueueLimits = {
  runMs: DEFAULT_REQUEST_TIMEOUT_MS,
  stuckMs: 300_000,
  progressMs: 5_000,
};

/** What the queue has to know about a tool call besides its command. */
export interface CallInfo {
  /** Tool name, for the messages an agent reads. */
  tool: string;
  mutates: boolean;
  /** Aborted when the client cancels the call or closes the connection. */
  signal?: AbortSignal;
  /** Set if the client asked for progress. */
  progress?: (message: string) => void;
}

interface QueuedCall extends CallInfo {
  command: string;
  params: unknown;
  queuedAt: number;
  startedAt: number;
  /** Tools that change something and were sent while this call waited. */
  changes: Set<string>;
  /** Ends the call for the client. Only the first use counts. */
  finish: (outcome: { result: unknown } | { error: Error }) => void;
  stuckTimer?: NodeJS.Timeout;
}

function seconds(ms: number): string {
  return `${ms < 10_000 ? Math.round(ms / 100) / 10 : Math.round(ms / 1000)} s`;
}

const NOTE_DESCRIPTION =
  "Only if the call waited for others while changes were sent: which tools made them. The result probably includes them.";

/** The result schema of a command, with the `note` that this server may add. */
export function queuedResultSchema<T extends JsonSchema>(command: string, schema: T): T {
  if (!QUEUED_COMMANDS.has(command)) return schema;
  const note = { description: NOTE_DESCRIPTION, type: "string" };
  return { ...schema, properties: { ...asObject(schema["properties"]), note } };
}

export class EngineQueue {
  private readonly waiting: QueuedCall[] = [];
  /** The call the engine works on. It stays here after a timeout or a cancellation, until the engine answers. */
  private running: QueuedCall | undefined;
  private readonly limits: QueueLimits;

  constructor(
    private readonly engine: CommandTransport,
    limits: Partial<QueueLimits> = {},
  ) {
    this.limits = { ...DEFAULT_QUEUE_LIMITS, ...limits };
  }

  /**
   * Sends a command, or queues it. What can be sent now is sent before this returns, so calls reach the engine in the
   * order in which they came in.
   */
  request(command: string, params: unknown, info: CallInfo): Promise<unknown> {
    return QUEUED_COMMANDS.has(command) ? this.enqueue(command, params, info) : this.sendAtOnce(command, params, info);
  }

  private async sendAtOnce(command: string, params: unknown, { tool, mutates }: CallInfo): Promise<unknown> {
    if (mutates) for (const call of this.waiting) call.changes.add(tool);
    try {
      return await this.engine.request(command, params);
    } catch (error) {
      if (!(error instanceof EngineTimeoutError)) throw error;
      let message = error.message;
      if (this.running) {
        const busy = seconds(Date.now() - this.running.startedAt);
        message += `; it probably waited, because the engine has been busy with ${this.running.tool} for ${busy}`;
      }
      if (mutates) message += ". The engine may still carry it out: check the project before you repeat it";
      throw new EngineTimeoutError(message, error.data);
    }
  }

  private enqueue(command: string, params: unknown, info: CallInfo): Promise<unknown> {
    return new Promise((resolve, reject) => {
      const { signal } = info;
      let progressTimer: NodeJS.Timeout | undefined;
      let finished = false;
      const cancel = (): void => {
        const index = this.waiting.indexOf(call);
        if (index >= 0) this.waiting.splice(index, 1);
        // Nobody gets this error: the client has given up. A call that was sent keeps the engine busy.
        call.finish({ error: new EngineConnectionError(`${call.tool} was cancelled`) });
      };
      const call: QueuedCall = {
        ...info,
        command,
        params,
        queuedAt: Date.now(),
        startedAt: 0,
        changes: new Set(),
        finish: (outcome) => {
          if (finished) return;
          finished = true;
          clearInterval(progressTimer);
          clearTimeout(call.stuckTimer);
          signal?.removeEventListener("abort", cancel);
          if ("error" in outcome) reject(outcome.error);
          else resolve(outcome.result);
        },
      };
      if (signal?.aborted === true) {
        cancel();
        return;
      }
      signal?.addEventListener("abort", cancel);
      if (info.progress) {
        progressTimer = setInterval(() => {
          this.report(call);
        }, this.limits.progressMs);
      }
      if (this.running) {
        this.waiting.push(call);
        this.watchForStandstill(call);
        this.report(call);
      } else {
        this.send(call);
      }
    });
  }

  private send(call: QueuedCall): void {
    this.running = call;
    call.startedAt = Date.now();
    clearTimeout(call.stuckTimer);
    for (const other of this.waiting) this.watchForStandstill(other); // the queue moved
    this.report(call);

    let limit: NodeJS.Timeout | undefined;
    const onSent = (): void => {
      limit = setTimeout(() => {
        call.finish({ error: this.ranTooLong(call) });
      }, this.limits.runMs);
    };
    this.engine.request(call.command, call.params, { noTimeLimit: true, onSent }).then(
      (result) => {
        clearTimeout(limit);
        call.finish({ result: this.withNote(call, result) });
        this.sendNext();
      },
      (error: unknown) => {
        clearTimeout(limit);
        const failure = error instanceof Error ? error : new Error(String(error));
        call.finish({ error: failure });
        if (failure instanceof EngineConnectionError) this.failWaiting(call, failure);
        this.sendNext();
      },
    );
  }

  private sendNext(): void {
    this.running = undefined;
    const next = this.waiting.shift();
    if (next) this.send(next);
  }

  /**
   * The engine is gone. The calls that waited are not sent to the next one: a restarted engine has an empty project, and
   * they would measure silence instead of failing.
   */
  private failWaiting(running: QueuedCall, cause: EngineConnectionError): void {
    for (const call of this.waiting.splice(0)) {
      const message = `${call.tool} waited for ${running.tool} and was not sent: ${cause.message}`;
      const error =
        cause instanceof EngineExitedError
          ? new EngineExitedError(message, cause.exitCode, cause.signal)
          : new EngineConnectionError(message);
      call.finish({ error });
    }
  }

  private watchForStandstill(call: QueuedCall): void {
    clearTimeout(call.stuckTimer);
    call.stuckTimer = setTimeout(() => {
      const index = this.waiting.indexOf(call);
      if (index < 0 || !this.running) return;
      this.waiting.splice(index, 1);
      const now = Date.now();
      const waited = now - call.queuedAt;
      call.finish({
        error: new EngineBusyError(
          `${call.tool} waited ${seconds(waited)} and was not sent, so nothing was done: the engine has been busy with ` +
            `${this.running.tool} for ${seconds(now - this.running.startedAt)}. Try again later; if that does not help, ` +
            "the app may hang.",
          { waitedMs: waited, ranMs: 0 },
        ),
      });
    }, this.limits.stuckMs);
  }

  private ranTooLong(call: QueuedCall): EngineTimeoutError {
    const waited = call.startedAt - call.queuedAt;
    const file = WRITES_FILE.has(call.command) ? "still writes the file" : "still finishes it, but the result is lost";
    return new EngineTimeoutError(
      `${call.tool} ran too long: the engine did not finish it within ${seconds(this.limits.runMs)} after it was sent ` +
        `(it waited ${seconds(waited)} for other calls before, which does not count). The engine ${file}; the next ` +
        "analysis, render or export waits for that. Ask for less at once, e.g. a shorter range.",
      { waitedMs: waited, ranMs: Date.now() - call.startedAt },
    );
  }

  private withNote(call: QueuedCall, result: unknown): unknown {
    const object = asObject(result);
    if (!object || call.changes.size === 0) return result;
    const waited = seconds(call.startedAt - call.queuedAt);
    const note =
      `This call waited ${waited} for others. Changes sent meanwhile are probably included: ` +
      `${[...call.changes].join(", ")}.`;
    return { ...object, note };
  }

  private report(call: QueuedCall): void {
    if (!call.progress) return;
    const now = Date.now();
    if (call === this.running) {
      call.progress(`${call.tool} is running (${seconds(now - call.startedAt)})`);
    } else if (this.running) {
      const ahead = this.waiting.indexOf(call) + 1;
      call.progress(
        `${call.tool} is waiting (${seconds(now - call.queuedAt)}), ${ahead} ahead; the engine is busy with ` +
          `${this.running.tool} (${seconds(now - this.running.startedAt)})`,
      );
    }
  }
}
