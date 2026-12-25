// T-209: long renders of one agent go to the engine one after another.
//
// The engine runs them one at a time and answers little else meanwhile. An agent that sends four analyses at once would
// use up the time limit of the last one while the first three run. So this server keeps them in a queue: the next one is
// sent when the engine has answered the one before, and its time limit starts when it is sent. After a timeout the
// engine is still busy, so the queue waits for the late answer.
//
// All other calls go to the engine at once, also while calls wait here. A call that waited therefore sees the changes
// sent in the meantime; its result says so (`note`). The exception are the commands that replace the project: they wait
// for the renders sent before them, and the calls sent after them wait for their answer. If the project is not replaced,
// those calls end without being sent. So nothing runs on a project it was not meant for. See docs/decisions/T-209.md.
import { commandRegistry, type JsonSchema } from "@vibe-daw/schema";
import {
  DEFAULT_REQUEST_TIMEOUT_MS,
  EngineBusyError,
  EngineConnectionError,
  EngineExitedError,
  EngineTimeoutError,
  NotSentError,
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

/** The commands that open another project or version: those whose handlers call CommandContext::setProject. */
export const PROJECT_COMMANDS: ReadonlySet<string> = new Set([
  "project.new",
  "project.open",
  "recovery.restore",
  "version.switch",
  "version.toggleAB",
]);

/** Undoable commands that cannot change what an analysis measures. */
const SILENT_EDITS: ReadonlySet<string> = new Set([
  "track.rename",
  "track.setColor",
  "track.setInput",
  "track.setMonitor",
]);

/** Commands that can change what a waiting call measures; the note names them. */
const AUDIBLE_COMMANDS: ReadonlySet<string> = new Set([
  "edit.redo",
  "edit.undo",
  ...Object.values(commandRegistry)
    .filter(({ name, undoable }) => undoable && !SILENT_EDITS.has(name))
    .map(({ name }) => name),
]);

/** Those that write a file, also if nobody waits for the answer any more. */
const WRITES_FILE: ReadonlySet<string> = new Set(["export.audio", "project.render"]);

export interface QueueLimits {
  /** Time limit of a queued call from the moment it is sent (ms). */
  runMs: number;
  /**
   * How long the engine may work on one queued call before the calls that wait for it fail (ms), and every new one that
   * would have to wait. Far above runMs, because an engine that is only slow still answers; the limit is for one that hangs.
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

interface Call extends CallInfo {
  command: string;
  params: unknown;
  queuedAt: number;
  /** When it was sent to the engine; 0 while it waits. */
  startedAt: number;
  /** Tools that change what this call measures and were sent while it waited. */
  changes: Set<string>;
  /** Ends the call for the client. Only the first use counts. */
  finish: (outcome: { result: unknown } | { error: Error }) => void;
  progressTimer?: NodeJS.Timeout;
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

function changesNote({ changes }: Call): string {
  return changes.size === 0 ? "" : `Changes sent meanwhile are probably included: ${[...changes].join(", ")}.`;
}

export class EngineQueue {
  /** In the order in which the client sent them. */
  private readonly waiting: Call[] = [];
  /**
   * The render or project change the engine works on. It stays here after a cancellation until the engine answers, a
   * render also after a timeout.
   */
  private running: Call | undefined;
  /** The engine has worked on `running` for longer than stuckMs. */
  private stuck = false;
  private stuckTimer: NodeJS.Timeout | undefined;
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
    return new Promise((resolve, reject) => {
      const { signal } = info;
      let finished = false;
      const cancel = (): void => {
        const index = this.waiting.indexOf(call);
        if (index >= 0) this.waiting.splice(index, 1);
        // Nobody gets this error: the client has given up. A call that was sent keeps the engine busy.
        call.finish({ error: new EngineConnectionError(`${call.tool} was cancelled`) });
        if (!PROJECT_COMMANDS.has(command)) return;
        // Do not release the calls behind it: they were meant for the other project, and the client may be about to
        // cancel them, too, one message after the other.
        if (index >= 0) this.failBehindChange(call, "was cancelled", index);
        else if (this.running === call) this.failBehindChange(call, "was cancelled");
      };
      const call: Call = {
        ...info,
        command,
        params,
        queuedAt: Date.now(),
        startedAt: 0,
        changes: new Set(),
        finish: (outcome) => {
          if (finished) return;
          finished = true;
          clearInterval(call.progressTimer);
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
      this.waiting.push(call);
      this.advance();
      const waits = call.startedAt === 0;
      if (waits && this.stuck) {
        this.failStuck();
        return;
      }
      if (info.progress && (waits || QUEUED_COMMANDS.has(command))) {
        this.report(call);
        call.progressTimer = setInterval(() => {
          this.report(call);
        }, this.limits.progressMs);
      }
    });
  }

  /**
   * Sends what may go now: the next render if none runs, a command that replaces the project if nothing is before it, and
   * any other one unless such a command is before it and not yet answered.
   */
  private advance(): void {
    if (this.running && PROJECT_COMMANDS.has(this.running.command)) return;
    let index = 0; // the calls before it are renders that stay
    for (let call = this.waiting[index]; call; call = this.waiting[index]) {
      const isRender = QUEUED_COMMANDS.has(call.command);
      const changesProject = PROJECT_COMMANDS.has(call.command);
      if (this.running && changesProject) return;
      if (this.running && isRender) {
        ++index;
        continue;
      }
      this.waiting.splice(index, 1);
      if (isRender) {
        this.startRender(call);
      } else if (changesProject) {
        void this.changeProject(call);
        return;
      } else {
        if (AUDIBLE_COMMANDS.has(call.command))
          for (const overtaken of this.waiting.slice(0, index)) overtaken.changes.add(call.tool);
        void this.sendAtOnce(call);
      }
    }
  }

  /** Sends a command that replaces the project. The calls behind it follow when it has succeeded. */
  private async changeProject(call: Call): Promise<void> {
    this.running = call;
    const error = await this.sendAtOnce(call);
    this.running = undefined;
    if (error instanceof EngineTimeoutError) this.failBehindChange(call, "timed out");
    else if (error instanceof EngineConnectionError) this.failWaiting(call, error);
    else if (error) this.failBehindChange(call, `failed (${error.message})`);
    this.advance();
  }

  /** Returns the error of the call, if it failed. */
  private async sendAtOnce(call: Call): Promise<Error | undefined> {
    const { command, params, mutates } = call;
    const before = this.running;
    this.started(call);
    try {
      call.finish({ result: await this.engine.request(command, params) });
      return undefined;
    } catch (thrown) {
      let error = thrown instanceof Error ? thrown : new Error(String(thrown));
      if (error instanceof EngineTimeoutError) {
        let { message } = error;
        if (before && before === this.running) {
          const busy = seconds(Date.now() - before.startedAt);
          message += `; it probably waited, because the engine has been busy with ${before.tool} for ${busy}`;
        }
        if (mutates) message += ". The engine may still carry it out: check the project before you repeat it";
        error = new EngineTimeoutError(message, error.data);
      }
      call.finish({ error });
      return error;
    }
  }

  private startRender(call: Call): void {
    this.running = call;
    this.started(call);
    this.stuckTimer = setTimeout(() => {
      this.stuck = true;
      this.failStuck();
    }, this.limits.stuckMs).unref();

    let limit: NodeJS.Timeout | undefined;
    const onSent = (): void => {
      limit = setTimeout(() => {
        call.finish({ error: this.ranTooLong(call) });
      }, this.limits.runMs);
    };
    const ended = (): void => {
      clearTimeout(limit);
      clearTimeout(this.stuckTimer);
      this.stuck = false;
      this.running = undefined;
      this.advance();
    };
    this.engine.request(call.command, call.params, { noTimeLimit: true, onSent }).then(
      (result) => {
        call.finish({ result: this.withNote(call, result) });
        ended();
      },
      (error: unknown) => {
        const failure = error instanceof Error ? error : new Error(String(error));
        call.finish({ error: failure });
        if (failure instanceof EngineConnectionError) this.failWaiting(call, failure);
        ended();
      },
    );
  }

  private started(call: Call): void {
    call.startedAt = Date.now();
    if (call.progressTimer) this.report(call);
  }

  /**
   * The engine is gone. The calls that waited are not sent to the next one: a restarted engine has an empty project, and
   * they would measure silence instead of failing.
   */
  private failWaiting(running: Call, cause: EngineConnectionError): void {
    for (const call of this.waiting.splice(0)) {
      const message = `${call.tool} waited for ${running.tool} and was not sent: ${cause.message}`;
      const error =
        cause instanceof EngineExitedError
          ? new EngineExitedError(message, cause.exitCode, cause.signal)
          : new EngineConnectionError(message);
      call.finish({ error });
    }
  }

  /** Ends the calls from `from` on, which were sent after `change`: the project they were meant for is not open. */
  private failBehindChange(change: Call, reason: string, from = 0): void {
    const now = Date.now();
    for (const call of this.waiting.splice(from)) {
      const message =
        `${call.tool} was not sent, because ${change.tool} before it ${reason}. Nothing was done. Check which project ` +
        "or version is open before you repeat it.";
      call.finish({ error: new NotSentError(message, { waitedMs: now - call.queuedAt, ranMs: 0 }) });
    }
  }

  private failStuck(): void {
    const { running } = this;
    if (!running) return;
    const now = Date.now();
    for (const call of this.waiting.splice(0)) {
      const waited = now - call.queuedAt;
      const message =
        `${call.tool} waited ${seconds(waited)} and was not sent, so nothing was done: the engine has been busy with ` +
        `${running.tool} for ${seconds(now - running.startedAt)}. Try again later; if that does not help, the app may hang.`;
      call.finish({ error: new EngineBusyError(message, { waitedMs: waited, ranMs: 0 }) });
    }
  }

  private ranTooLong(call: Call): EngineTimeoutError {
    const waited = call.startedAt - call.queuedAt;
    const file = WRITES_FILE.has(call.command) ? "still writes the file" : "still finishes it, but the result is lost";
    const changes = changesNote(call);
    return new EngineTimeoutError(
      `${call.tool} ran too long: the engine did not finish it within ${seconds(this.limits.runMs)} after it was sent ` +
        `(it waited ${seconds(waited)} for other calls before, which does not count). The engine ${file}; the next ` +
        `analysis, render or export waits for that. ${changes === "" ? "" : `${changes} `}Ask for less at once, e.g. a ` +
        "shorter range, unless the engine was busy with something else, such as a plugin scan.",
      { waitedMs: waited, ranMs: Date.now() - call.startedAt },
    );
  }

  private withNote(call: Call, result: unknown): unknown {
    const object = asObject(result);
    if (!object || call.changes.size === 0) return result;
    const waited = seconds(call.startedAt - call.queuedAt);
    return { ...object, note: `This call waited ${waited} for others. ${changesNote(call)}` };
  }

  private report(call: Call): void {
    const now = Date.now();
    if (call.startedAt > 0) {
      call.progress?.(`${call.tool} is running (${seconds(now - call.startedAt)})`);
    } else if (this.running) {
      const ahead = this.waiting.indexOf(call) + 1;
      call.progress?.(
        `${call.tool} is waiting (${seconds(now - call.queuedAt)}), ${ahead} ahead; the engine is busy with ` +
          `${this.running.tool} (${seconds(now - this.running.startedAt)})`,
      );
    }
  }
}
