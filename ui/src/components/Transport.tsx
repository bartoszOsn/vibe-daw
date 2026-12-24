// Transport bar (T-032): tempo and time signature fields, play/pause (also Space), stop, loop toggle and the
// playhead position in bars.beats.sixteenths. Tempo, time signature and loop come from the project
// snapshot, play state and position from the transport store (transport.get polling); every change is an
// engine command, so the fields show what the engine reports once the command is done.
// T-075 adds the record button (F9, as in Ableton Live; transport.record, refusals shown in the status bar),
// the metronome toggle and the count-in selector (transport.setMetronome), read from the transport store.
// T-189: Play turns into Pause while the engine plays; where Pause and Stop leave the playhead is the engine's rule.
import type { CommandParams, Project, TimeSignature, TransportState } from "@vibe-daw/schema";
import { useCallback, useEffect, useRef, useState } from "react";
import { type EngineClient, RpcError } from "../engine/rpcClient";
import { isEditableTarget } from "../keyboard/isEditableTarget";
import { recordFailureMessage } from "../recording/recordRefusal";
import {
  formatBarsBeatsSixteenths,
  formatTempo,
  formatTimeSignature,
  parseTempo,
  parseTimeSignature,
  tempoLimits,
} from "../transport/transportFormat";
import { type TransportStore, useTransportValue } from "../transport/transportStore";
import type { VersionsState } from "../versions/useVersions";
import { abButtonText } from "../versions/versionModel";
import "./Transport.css";

/** Transport commands the bar sends; each returns the new TransportState. */
type TransportCommand =
  | "transport.play"
  | "transport.pause"
  | "transport.stop"
  | "transport.setTempo"
  | "transport.setTimeSignature"
  | "transport.setLoop"
  | "transport.setMetronome";

/** Count-in choices of transport.setMetronome countInBars. */
const COUNT_IN_LABELS = ["No count-in", "Count-in 1 bar", "Count-in 2 bars"] as const;

const DEFAULT_SIGNATURE: TimeSignature = { numerator: 4, denominator: 4 };

function isSpace(event: KeyboardEvent): boolean {
  return event.code === "Space" || event.key === " ";
}

/**
 * Space on a menu item activates it (WAI-ARIA menu pattern) and on a menu button (e.g. File/Edit in the
 * menu bar, `aria-haspopup`) opens its menu, instead of toggling playback.
 */
function isInMenu(target: EventTarget | null): boolean {
  return target instanceof Element && target.closest('[role="menu"], [aria-haspopup]') !== null;
}

/** Space is left to the focused element: text entry, menus and menu buttons. */
function ownsSpace(target: EventTarget | null): boolean {
  return isEditableTarget(target) || isInMenu(target);
}

/** What a field sends: the text to show until the engine answers, and the command's outcome. */
interface Commit {
  /** The entry as the engine will report it (e.g. "128.50" for "128.5"). */
  shown: string;
  /** Resolves with the engine's value from the command result, or null if the command failed. */
  done: Promise<string | null>;
}

/**
 * A text field that shows the engine's value and sends an edit on Enter or when it loses focus. Escape
 * or an invalid entry restores the engine's value. Only text the user typed is a draft; a field that has
 * focus but was not edited keeps showing the engine's live value and sends nothing on blur, so it never
 * reverts a change made by another client (the AI agent). After a commit the sent value stays visible
 * until the engine's new value arrives (no flicker back to the old value); it is never a second source of
 * truth.
 */
function CommitField({
  label,
  value,
  revision,
  disabled,
  className,
  width,
  title,
  onCommit,
}: {
  label: string;
  value: string;
  /**
   * The engine snapshot `value` comes from (the project object; a new one arrives with every
   * project.changed). A sent value is shown only until the next snapshot, which compares snapshots
   * rather than values: an undo right after the commit can bring the old value back before the UI ever
   * rendered the new one.
   */
  revision: object | null;
  disabled: boolean;
  className: string;
  width: number;
  title: string;
  /** Called with the typed text; returns null for invalid text (nothing is sent). */
  onCommit: (text: string) => Commit | null;
}) {
  // The user's typed text; null while the field is not edited.
  const [draft, setDraft] = useState<string | null>(null);
  // A sent value, shown while the snapshot is still `base` (the one at the time of the commit).
  const [pending, setPending] = useState<{ shown: string; base: object | null; value: string } | null>(null);
  // Set by Escape so the blur that follows discards the draft instead of sending it.
  const cancelled = useRef(false);
  // A newer snapshot reports the engine's value, so the sent value is done. Adjusting state while
  // rendering, as React recommends.
  if (pending !== null && pending.base !== revision) setPending(null);
  const shownPending = pending !== null && pending.base === revision ? pending.shown : null;
  return (
    <input
      type="text"
      className={`lcd lcd-input ${className}`}
      aria-label={label}
      title={title}
      size={width}
      spellCheck={false}
      autoComplete="off"
      disabled={disabled}
      value={draft ?? shownPending ?? value}
      onFocus={(event) => {
        cancelled.current = false;
        event.currentTarget.select();
      }}
      onChange={(event) => setDraft(event.currentTarget.value)}
      onBlur={() => {
        setDraft(null);
        if (cancelled.current || draft === null) return;
        const commit = onCommit(draft);
        if (commit === null || commit.shown === value) return;
        const entry = { shown: commit.shown, base: revision, value };
        setPending(entry);
        void commit.done.then((result) => {
          // Failed, or the engine kept its value (no project.changed follows): stop showing the sent
          // value. Otherwise the next snapshot replaces it as soon as project.changed arrives.
          if (result === null || result === entry.value)
            setPending((current) => (current === entry ? null : current));
        });
      }}
      onKeyDown={(event) => {
        if (event.key === "Enter") {
          event.currentTarget.blur();
        } else if (event.key === "Escape") {
          cancelled.current = true;
          event.currentTarget.blur();
        }
      }}
    />
  );
}

function isF9(event: KeyboardEvent): boolean {
  return event.key === "F9" || event.code === "F9";
}

function PositionDisplay({ store, signature }: { store: TransportStore; signature: TimeSignature }) {
  const position = useTransportValue(store, (state) => state?.position ?? null);
  return (
    <div
      className="lcd lcd-position"
      role="timer"
      aria-label="Position"
      title="Playhead position (bars.beats.sixteenths)"
      data-testid="position-display"
      data-position={position ?? ""}
    >
      <span className="lcd-value">
        {position === null ? "—" : formatBarsBeatsSixteenths(position, signature)}
      </span>
    </div>
  );
}

export function Transport({
  client,
  project,
  store,
  refresh,
  onError,
  versions,
}: {
  client: EngineClient;
  project: Project | null;
  store: TransportStore;
  /** Polls the transport state at once (after a command changed it). */
  refresh: () => void;
  onError: (message: string) => void;
  /** Version list (for the A/B button's names) and the in-flight flag shared with the Versions panel. */
  versions: VersionsState;
}) {
  const playing = useTransportValue(store, (state) => state?.playing ?? false);
  const recordingActive = useTransportValue(store, (state) => state?.recording.active ?? false);
  // During the count-in the playhead runs before the take's start.
  const countingIn = useTransportValue(
    store,
    (state) =>
      state?.recording.active === true &&
      state.recording.currentBeat !== undefined &&
      state.recording.startBeat !== undefined &&
      state.recording.currentBeat < state.recording.startBeat,
  );
  const metronomeEnabled = useTransportValue(store, (state) => state?.metronome.enabled ?? false);
  const countInBars = useTransportValue(store, (state) => state?.metronome.countInBars ?? 0);
  const transportLoaded = useTransportValue(store, (state) => state !== null);
  const enabled = project !== null;
  const signature = project?.timeSignature ?? DEFAULT_SIGNATURE;
  const loopEnabled = project?.loop.enabled ?? false;

  /** Sends a transport command; resolves with the new state, or null after reporting a failure. */
  const run = useCallback(
    <N extends TransportCommand>(
      method: N,
      params: CommandParams<N>,
      what: string,
    ): Promise<TransportState | null> =>
      client.call(method, params).then(
        (state) => {
          store.set(state);
          refresh(); // polls fast at once if playback started
          return state;
        },
        (reason: unknown) => {
          onError(`Could not ${what}: ${reason instanceof Error ? reason.message : String(reason)}`);
          refresh();
          return null;
        },
      ),
    [client, store, refresh, onError],
  );

  const togglePlay = useCallback((): void => {
    if (store.getSnapshot()?.playing === true) void run("transport.pause", {}, "pause playback");
    else void run("transport.play", {}, "start playback");
  }, [run, store]);

  // Record (button and F9): starts a recording on the armed tracks; while recording it finishes the take
  // and stops (transport.pause: the playhead stays at the end of the take), since the engine has no "stop
  // recording but keep playing" command. A refusal (nothing armed, loop on) is explained in the status bar.
  const recordBusy = useRef(false);
  const toggleRecord = useCallback((): void => {
    if (recordBusy.current) return;
    if (store.getSnapshot()?.recording.active === true) {
      void run("transport.pause", {}, "stop recording");
      return;
    }
    recordBusy.current = true;
    client.call("transport.record", {}).then(
      (state) => {
        recordBusy.current = false;
        store.set(state);
        refresh();
      },
      (reason: unknown) => {
        recordBusy.current = false;
        onError(recordFailureMessage(reason));
        refresh();
      },
    );
  }, [client, store, refresh, onError, run]);

  // T-190: a button of a MIDI keyboard was refused; its command had no caller, so the engine tells every client.
  useEffect(
    () =>
      client.onNotification("transport.buttonRefused", ({ command, code, reason, message }) =>
        onError(
          command === "transport.record"
            ? recordFailureMessage(new RpcError(0, message, { code, reason }))
            : `The transport button of the MIDI keyboard did not work: ${message}`,
        ),
      ),
    [client, onError],
  );

  // F9 records anywhere except while typing (Ableton Live's shortcut).
  useEffect(() => {
    if (!enabled) return;
    const onKeyDown = (event: KeyboardEvent): void => {
      if (!isF9(event) || event.ctrlKey || event.metaKey || event.altKey || event.shiftKey) return;
      if (event.defaultPrevented || isEditableTarget(event.target)) return;
      event.preventDefault();
      if (!event.repeat) toggleRecord();
    };
    window.addEventListener("keydown", onKeyDown);
    return () => window.removeEventListener("keydown", onKeyDown);
  }, [enabled, toggleRecord]);

  const toggleMetronome = useCallback((): void => {
    const current = store.getSnapshot()?.metronome.enabled ?? false;
    void run("transport.setMetronome", { enabled: !current }, "switch the metronome");
  }, [run, store]);

  // The newest loop state the engine reported: from the project snapshot (project.changed, e.g. an
  // agent's toggle) or from the transport store (polls and command results), whichever arrived last. Both
  // come over the same connection in order, so the last one is the engine's current state.
  const loopLatest = useRef<boolean>(loopEnabled);
  const projectLoop = project?.loop ?? null;
  useEffect(() => {
    if (projectLoop !== null) loopLatest.current = projectLoop.enabled;
  }, [projectLoop]);
  useEffect(
    () =>
      store.subscribe(() => {
        const state = store.getSnapshot();
        if (state !== null) loopLatest.current = state.loop.enabled;
      }),
    [store],
  );

  // The loop state the last Loop click asked for, until its command is answered. A second click before
  // the project snapshot (or even the first command's result) arrives toggles from this value, so two
  // quick clicks switch looping on and off again instead of sending "on" twice.
  const loopRequested = useRef<boolean | null>(null);
  const toggleLoop = useCallback((): void => {
    const current = loopRequested.current ?? loopLatest.current;
    const next = !current;
    loopRequested.current = next;
    void run("transport.setLoop", { enabled: next }, "switch the loop").then(() => {
      if (loopRequested.current === next) loopRequested.current = null;
    });
  }, [run]);

  // A/B button (T-082): switches between the two versions picked in the Versions panel (version.setAB) and shows
  // the active slot from the project snapshot (project.ab, updated by project.changed after every toggle, also an
  // agent's). Not sent while another version command (a toggle, or a switch in the Versions panel) runs.
  const ab = project?.ab;
  const { run: runVersionCommand, busy: versionBusy, list: versionList } = versions;
  const toggleAB = useCallback((): void => {
    void runVersionCommand("switch A/B", () => client.call("version.toggleAB", {})).then((result) => {
      if (result !== null) store.set(result.transport);
      refresh(); // also after a failure, like the bar's other commands
    });
  }, [client, store, refresh, runVersionCommand]);
  const abText = abButtonText(ab, versionList?.versions ?? []);

  // Space toggles playback anywhere except while typing, in a menu or on a focused menu button (where it
  // opens the menu). Handled on keydown and its default prevented on keyup too, so a focused button is not
  // also clicked and a scroll container does not scroll.
  useEffect(() => {
    if (!enabled) return;
    const onKeyDown = (event: KeyboardEvent): void => {
      if (!isSpace(event) || event.ctrlKey || event.metaKey || event.altKey || event.defaultPrevented) return;
      if (ownsSpace(event.target)) return;
      event.preventDefault();
      if (!event.repeat) togglePlay();
    };
    const onKeyUp = (event: KeyboardEvent): void => {
      if (isSpace(event) && !ownsSpace(event.target)) event.preventDefault();
    };
    window.addEventListener("keydown", onKeyDown);
    window.addEventListener("keyup", onKeyUp);
    return () => {
      window.removeEventListener("keydown", onKeyDown);
      window.removeEventListener("keyup", onKeyUp);
    };
  }, [enabled, togglePlay]);

  return (
    <div className="transport" role="group" aria-label="Transport">
      <CommitField
        label="Tempo"
        className="lcd-tempo"
        width={6}
        title={`Tempo in BPM (${String(tempoLimits.min)}–${String(tempoLimits.max)})`}
        disabled={!enabled}
        revision={project}
        value={project === null ? "—" : formatTempo(project.tempoBpm)}
        onCommit={(text) => {
          const tempoBpm = parseTempo(text);
          if (tempoBpm === null) return null;
          return {
            shown: formatTempo(tempoBpm),
            done: run("transport.setTempo", { tempoBpm }, "set the tempo").then((state) =>
              state === null ? null : formatTempo(state.tempoBpm),
            ),
          };
        }}
      />
      <span className="lcd-unit">BPM</span>
      <CommitField
        label="Time signature"
        className="lcd-signature"
        width={4}
        title="Time signature, e.g. 4/4, 3/4 or 6/8"
        disabled={!enabled}
        revision={project}
        value={project === null ? "—" : formatTimeSignature(project.timeSignature)}
        onCommit={(text) => {
          const parsed = parseTimeSignature(text);
          if (parsed === null) return null;
          return {
            shown: formatTimeSignature(parsed),
            done: run("transport.setTimeSignature", parsed, "set the time signature").then((state) =>
              state === null ? null : formatTimeSignature(state.timeSignature),
            ),
          };
        }}
      />
      <button
        type="button"
        className="transport-button transport-play"
        aria-label={playing ? "Pause" : "Play"}
        title={playing ? "Pause: the playhead stays here (Space)" : "Play (Space)"}
        data-playing={playing}
        disabled={!enabled}
        onClick={togglePlay}
      >
        <svg viewBox="0 0 16 16" aria-hidden="true">
          {playing ? <path d="M3.5 3h3v10h-3zM9.5 3h3v10h-3z" /> : <path d="M4 2.5v11l9-5.5z" />}
        </svg>
      </button>
      <button
        type="button"
        className="transport-button"
        aria-label="Stop"
        title="Stop and return to where playback started; when not playing, go to the song start"
        disabled={!enabled}
        onClick={() => void run("transport.stop", {}, "stop playback")}
      >
        <svg viewBox="0 0 16 16" aria-hidden="true">
          <rect x="3.5" y="3.5" width="9" height="9" />
        </svg>
      </button>
      <button
        type="button"
        className="transport-button transport-loop"
        aria-label="Loop"
        aria-pressed={loopEnabled}
        title="Loop on/off"
        disabled={!enabled}
        onClick={toggleLoop}
      >
        <svg viewBox="0 0 16 16" aria-hidden="true">
          <path d="M4 5h7l-2-2M12 11H5l2 2" />
        </svg>
      </button>
      <button
        type="button"
        className="transport-button transport-record"
        aria-label="Record"
        aria-pressed={recordingActive}
        aria-keyshortcuts="F9"
        title={recordingActive ? "Stop recording (F9)" : "Record on the armed tracks (F9)"}
        data-testid="record-button"
        data-recording={recordingActive}
        data-count-in={countingIn || undefined}
        disabled={!enabled}
        onClick={toggleRecord}
      >
        <svg viewBox="0 0 16 16" aria-hidden="true">
          <circle cx="8" cy="8" r="5" />
        </svg>
      </button>
      <PositionDisplay store={store} signature={signature} />
      <button
        type="button"
        className="transport-button transport-metronome"
        aria-label="Metronome"
        aria-pressed={metronomeEnabled}
        title="Metronome on/off. The click is never in renders or exports. It is added after the master meter, so it can push the device output above 0 dBFS while the meter shows no clipping."
        disabled={!enabled || !transportLoaded}
        onClick={toggleMetronome}
      >
        <svg viewBox="0 0 16 16" aria-hidden="true">
          <path d="M6 2h4l3 12H3zM8 11l4-7" />
        </svg>
      </button>
      <select
        className="transport-count-in"
        aria-label="Count-in"
        title="Bars of count-in before a recording starts"
        disabled={!enabled || !transportLoaded}
        value={countInBars}
        onChange={(event) =>
          void run(
            "transport.setMetronome",
            { countInBars: Number(event.currentTarget.value) },
            "set the count-in",
          )
        }
      >
        {COUNT_IN_LABELS.map((label, bars) => (
          <option key={label} value={bars}>
            {label}
          </option>
        ))}
      </select>
      <button
        type="button"
        className="transport-ab"
        aria-label={abText.label}
        title={abText.title}
        data-testid="ab-toggle"
        data-active-slot={ab?.active ?? ""}
        disabled={!enabled || ab === undefined || versionBusy}
        onClick={toggleAB}
      >
        <span className="transport-ab-slot" data-active={ab?.active === "a"}>
          A
        </span>
        <span className="transport-ab-slot" data-active={ab?.active === "b"}>
          B
        </span>
      </button>
    </div>
  );
}
