// Options > Preferences… (T-076, Ctrl/Cmd+, as in Ableton Live): the engine's audio device and MIDI inputs. Audio:
// driver type, output and input device, sample rate and buffer size of the open device, with the buffer and
// input/output/overall latency. MIDI: every input with an enable toggle and a switch that
// makes it a controller (T-190: the transport buttons of a keyboard, no notes). Each change is applied at once through
// audio.setDevice / midi.setInputEnabled / midi.setInputController (ADR-099; engine settings, not part of the project, not undoable) and the
// dialog then shows what the engine reports; a failed change shows the engine's error and re-reads the devices (the
// engine may have reopened the previous device or fallen back to Vibe Null). No polling: audio.getDevices rescans
// every driver, so the dialog reads it when it opens, after a change and on "Rescan".
import type { AudioDevices, MidiInput } from "@vibe-daw/schema";
import { type ReactNode, useCallback, useEffect, useId, useRef, useState } from "react";
import type { EngineClient } from "../engine/rpcClient";
import { DialogFrame } from "../files/DialogFrame";
import { isEditableTarget } from "../keyboard/isEditableTarget";
import {
  type AudioSettingChange,
  currentType,
  formatSampleRate,
  inputChoices,
  isPreferencesShortcut,
  isSingleDeviceType,
  latencyText,
  setDeviceParams,
  singleDeviceHasInputs,
  withCurrent,
} from "./audioSettings";
import "./midiInputs.css";

/** Opening a device can take a while (a type switch opens it twice, ADR-099). */
const DEVICE_TIMEOUT_MS = 30_000;

function errorText(reason: unknown): string {
  return reason instanceof Error ? reason.message : String(reason);
}

function AudioSection({
  devices,
  disabled,
  onChange,
}: {
  devices: AudioDevices;
  disabled: boolean;
  onChange: (change: AudioSettingChange) => void;
}) {
  const current = devices.current;
  const type = currentType(devices);
  const outputs = type?.outputDevices ?? [];
  // ASIO (Windows) and the Vibe devices have one device for input and output (T-117).
  const single = isSingleDeviceType(devices);
  const latency = current === undefined ? null : latencyText(current);
  return (
    <fieldset className="export-group" disabled={disabled}>
      <legend>Audio</legend>
      <div className="export-grid prefs-grid">
        <label className="dialog-field">
          <span>Driver type</span>
          <select
            value={current?.type ?? ""}
            onChange={(event) => onChange({ field: "type", value: event.target.value })}
          >
            {current === undefined ? <option value="">None</option> : null}
            {devices.types.map((entry) => (
              <option key={entry.name} value={entry.name}>
                {entry.name}
              </option>
            ))}
          </select>
        </label>
        {single && current !== undefined ? (
          <label className="dialog-field">
            <span>Audio device</span>
            <select
              value={current.outputDevice}
              onChange={(event) =>
                onChange({
                  field: "device",
                  value: event.target.value,
                  withInputs: current.inputDevice !== "",
                })
              }
            >
              {!outputs.includes(current.outputDevice) ? (
                <option value={current.outputDevice}>{current.outputDevice}</option>
              ) : null}
              {outputs.map((name) => (
                <option key={name} value={name}>
                  {name}
                </option>
              ))}
            </select>
          </label>
        ) : (
          <>
            <label className="dialog-field">
              <span>Output device</span>
              <select
                value={current?.outputDevice ?? ""}
                disabled={current === undefined}
                onChange={(event) => onChange({ field: "outputDevice", value: event.target.value })}
              >
                {current !== undefined && !outputs.includes(current.outputDevice) ? (
                  <option value={current.outputDevice}>{current.outputDevice}</option>
                ) : null}
                {outputs.map((name) => (
                  <option key={name} value={name}>
                    {name}
                  </option>
                ))}
              </select>
            </label>
            <label className="dialog-field">
              <span>Input device</span>
              <select
                value={current?.inputDevice ?? ""}
                disabled={current === undefined}
                onChange={(event) => onChange({ field: "inputDevice", value: event.target.value })}
              >
                {inputChoices(devices).map((name) => (
                  <option key={name} value={name}>
                    {name === "" ? "No input" : name}
                  </option>
                ))}
              </select>
            </label>
          </>
        )}
        <label className="dialog-field">
          <span>Sample rate</span>
          <select
            value={current?.sampleRate ?? ""}
            disabled={current === undefined}
            onChange={(event) => onChange({ field: "sampleRate", value: Number(event.target.value) })}
          >
            {withCurrent(devices.sampleRates, current?.sampleRate).map((rate) => (
              <option key={rate} value={rate}>
                {formatSampleRate(rate)}
              </option>
            ))}
          </select>
        </label>
        <label className="dialog-field">
          <span>Buffer size</span>
          <select
            value={current?.bufferSize ?? ""}
            disabled={current === undefined}
            onChange={(event) => onChange({ field: "bufferSize", value: Number(event.target.value) })}
          >
            {withCurrent(devices.bufferSizes, current?.bufferSize).map((size) => (
              <option key={size} value={size}>
                {`${String(size)} samples`}
              </option>
            ))}
          </select>
        </label>
      </div>
      {single && current !== undefined ? (
        <label className="export-check" title="This driver uses one device for input and output">
          <input
            type="checkbox"
            checked={current.inputDevice !== ""}
            disabled={!singleDeviceHasInputs(devices)}
            onChange={(event) =>
              onChange({
                field: "inputDevice",
                value: event.target.checked ? current.outputDevice : "",
              })
            }
          />
          Use the device&apos;s inputs
        </label>
      ) : null}
      {current === undefined || latency === null ? (
        <p className="dialog-hint">No audio device is open.</p>
      ) : (
        <>
          <dl className="prefs-latency" aria-label="Latency">
            <div>
              <dt>Buffer</dt>
              <dd>{latency.buffer}</dd>
            </div>
            <div>
              <dt>Input latency</dt>
              <dd>{latency.input}</dd>
            </div>
            <div>
              <dt>Output latency</dt>
              <dd>{latency.output}</dd>
            </div>
            <div>
              <dt>Overall latency</dt>
              <dd>{latency.overall}</dd>
            </div>
          </dl>
          {current.isNull ? (
            <p className="dialog-hint">{`${current.type}: no audio hardware, nothing is audible.`}</p>
          ) : null}
        </>
      )}
    </fieldset>
  );
}

function MidiSection({
  inputs,
  disabled,
  onToggle,
  onController,
}: {
  inputs: readonly MidiInput[];
  disabled: boolean;
  onToggle: (input: MidiInput, enabled: boolean) => void;
  onController: (input: MidiInput, controller: boolean) => void;
}) {
  const nameId = useId();
  return (
    <fieldset className="export-group" disabled={disabled}>
      <legend>MIDI inputs</legend>
      {inputs.length === 0 ? (
        <p className="dialog-hint">No MIDI inputs found.</p>
      ) : (
        <ul className="prefs-midi-list" aria-label="MIDI inputs">
          {inputs.map((input, index) => (
            <li key={input.id} className="prefs-midi-input">
              <label className="export-check" title={input.id}>
                <input
                  type="checkbox"
                  checked={input.enabled}
                  onChange={(event) => onToggle(input, event.target.checked)}
                />
                <span id={`${nameId}-${String(index)}`}>{input.name}</span>
              </label>
              <label className="export-check" title="Its play, stop and record buttons control playback">
                <input
                  type="checkbox"
                  checked={input.controller}
                  aria-describedby={`${nameId}-${String(index)}`}
                  onChange={(event) => onController(input, event.target.checked)}
                />
                Controller
              </label>
              {input.controllerError !== undefined ? (
                <p className="prefs-midi-error">{input.controllerError}</p>
              ) : null}
            </li>
          ))}
        </ul>
      )}
      <p className="dialog-hint">
        Only enabled inputs can be monitored and recorded. A controller is the control port of a keyboard: its
        play, stop and record buttons work here, and it plays no notes.
      </p>
    </fieldset>
  );
}

function PreferencesDialog({
  client,
  canEdit,
  onClose,
}: {
  client: EngineClient;
  /** False on a read-only connection: the settings are shown, but the controls are disabled. */
  canEdit: boolean;
  onClose: () => void;
}) {
  const [devices, setDevices] = useState<AudioDevices | null>(null);
  const [midiInputs, setMidiInputs] = useState<readonly MidiInput[] | null>(null);
  const [audioLoadError, setAudioLoadError] = useState<string | null>(null);
  const [midiLoadError, setMidiLoadError] = useState<string | null>(null);
  const [error, setError] = useState<string | null>(null);
  // One command at a time: a device change can take a moment and changes what the other controls offer. Busy
  // from the start: the first read runs when the dialog opens.
  const [busy, setBusy] = useState(true);
  const mounted = useRef(true);
  useEffect(() => {
    mounted.current = true;
    return () => {
      mounted.current = false;
    };
  }, []);

  // The control that started the running command. Disabling it moves the focus to the page body, so it gets the
  // focus back when the command is done (a keyboard user can go on changing it).
  const focusAfterBusy = useRef<HTMLElement | null>(null);
  const startBusy = useCallback((): void => {
    const active = document.activeElement;
    focusAfterBusy.current = active instanceof HTMLElement && active !== document.body ? active : null;
    setBusy(true);
  }, []);
  useEffect(() => {
    if (busy) return;
    const target = focusAfterBusy.current;
    focusAfterBusy.current = null;
    const active = document.activeElement;
    const focusLost = active === null || active === document.body || active === target;
    if (target !== null && target.isConnected && focusLost && !target.matches(":disabled")) target.focus();
  }, [busy]);

  // Promise callbacks (not async/await), so the state is visibly set only once the engine answered.
  const loadAudio = useCallback(
    (): Promise<void> =>
      client.call("audio.getDevices", {}, { timeoutMs: DEVICE_TIMEOUT_MS }).then(
        (result) => {
          if (!mounted.current) return;
          setDevices(result);
          setAudioLoadError(null);
        },
        (reason: unknown) => {
          if (mounted.current) setAudioLoadError(`Could not read the audio devices: ${errorText(reason)}`);
        },
      ),
    [client],
  );

  const loadMidi = useCallback(
    (): Promise<void> =>
      client.call("midi.listInputs", {}).then(
        (result) => {
          if (!mounted.current) return;
          setMidiInputs(result.inputs);
          setMidiLoadError(null);
        },
        (reason: unknown) => {
          if (mounted.current) setMidiLoadError(`Could not read the MIDI inputs: ${errorText(reason)}`);
        },
      ),
    [client],
  );

  /** Runs one command with the controls disabled; a failure shows `failure` + the engine's message. */
  const run = useCallback(
    async (failure: string, action: () => Promise<void>, refresh: () => Promise<void>) => {
      startBusy();
      setError(null);
      try {
        await action();
      } catch (reason: unknown) {
        if (mounted.current) setError(`${failure}: ${errorText(reason)}`);
      }
      // Afterwards (also after a failure) the dialog shows what the engine reports now.
      await refresh();
      if (mounted.current) setBusy(false);
    },
    [startBusy],
  );

  const rescan = useCallback(async (): Promise<void> => {
    startBusy();
    await Promise.all([loadAudio(), loadMidi()]);
    if (mounted.current) setBusy(false);
  }, [startBusy, loadAudio, loadMidi]);

  useEffect(() => {
    void Promise.all([loadAudio(), loadMidi()]).then(() => {
      if (mounted.current) setBusy(false);
    });
  }, [loadAudio, loadMidi]);

  const changeAudio = (change: AudioSettingChange): void => {
    if (!canEdit) return;
    void run(
      "Could not change the audio device",
      async () => {
        const result = await client.call("audio.setDevice", setDeviceParams(change), {
          timeoutMs: DEVICE_TIMEOUT_MS,
        });
        if (mounted.current) setDevices(result);
      },
      loadAudio,
    );
  };

  const toggleMidi = (input: MidiInput, enabled: boolean): void => {
    if (!canEdit) return;
    // Shown at once; the midi.listInputs read afterwards confirms it (or reverts it if the engine refused).
    setMidiInputs(
      (inputs) => inputs?.map((entry) => (entry.id === input.id ? { ...entry, enabled } : entry)) ?? null,
    );
    void run(
      `Could not ${enabled ? "enable" : "disable"} ${input.name}`,
      async () => {
        await client.call("midi.setInputEnabled", { id: input.id, enabled });
      },
      loadMidi,
    );
  };

  const changeController = (input: MidiInput, controller: boolean): void => {
    if (!canEdit) return;
    // A port is either a controller or a normal input (the engine enables it for notes).
    setMidiInputs(
      (inputs) =>
        inputs?.map((entry) =>
          entry.id === input.id
            ? { id: entry.id, name: entry.name, enabled: !controller, controller }
            : entry,
        ) ?? null,
    );
    void run(
      `Could not change ${input.name}`,
      async () => {
        await client.call("midi.setInputController", { id: input.id, controller });
      },
      loadMidi,
    );
  };

  const loading =
    devices === null && midiInputs === null && audioLoadError === null && midiLoadError === null;
  return (
    <DialogFrame
      title="Preferences"
      description="Audio and MIDI devices of this computer. Changes apply at once and are kept for the next start; they are not part of the project and cannot be undone."
      className="dialog export-dialog prefs-dialog"
      onCancel={onClose}
      onSubmit={onClose}
    >
      {loading ? <p className="dialog-hint">Loading…</p> : null}
      {audioLoadError !== null ? (
        <p className="export-error" role="alert">
          {audioLoadError}
        </p>
      ) : devices !== null ? (
        <AudioSection devices={devices} disabled={busy || !canEdit} onChange={changeAudio} />
      ) : null}
      {midiLoadError !== null ? (
        <p className="export-error" role="alert">
          {midiLoadError}
        </p>
      ) : midiInputs !== null ? (
        <MidiSection
          inputs={midiInputs}
          disabled={busy || !canEdit}
          onToggle={toggleMidi}
          onController={changeController}
        />
      ) : null}
      {canEdit ? null : (
        <p className="dialog-hint">Read-only connection: the settings are shown but cannot be changed.</p>
      )}
      {error !== null ? (
        <p className="export-error" role="alert">
          {error}
        </p>
      ) : null}
      <div className="dialog-buttons">
        <button type="button" disabled={busy} onClick={() => void rescan()} title="Look for devices again">
          Rescan
        </button>
        <button type="submit" className="dialog-primary">
          Close
        </button>
      </div>
    </DialogFrame>
  );
}

/** The Preferences dialog: `open()` shows it (Options menu, Ctrl/Cmd+,), `dialog` is the element to render. */
export function usePreferencesDialog({
  client,
  connected,
  canEdit,
}: {
  client: EngineClient;
  connected: boolean;
  /** False on a read-only connection (the dialog then only shows the settings). */
  canEdit: boolean;
}): {
  open: () => void;
  dialog: ReactNode;
} {
  const [request, setRequest] = useState<number | null>(null);
  const nextId = useRef(0);
  const latestConnected = useRef(connected);
  useEffect(() => {
    latestConnected.current = connected;
  });
  // A dropped connection closes the dialog for good: it does not come back by itself on reconnecting. Adjusted
  // while rendering (React's "storing information from previous renders"), not in an effect.
  const [wasConnected, setWasConnected] = useState(connected);
  if (wasConnected !== connected) {
    setWasConnected(connected);
    if (!connected) setRequest(null);
  }

  const open = useCallback((): void => {
    if (!latestConnected.current) return;
    nextId.current += 1;
    setRequest(nextId.current);
  }, []);

  useEffect(() => {
    // Only keys that reach the window: not typed into a field, not inside another dialog (it stops them).
    const onKeyDown = (event: KeyboardEvent): void => {
      if (isEditableTarget(event.target) || !isPreferencesShortcut(event)) return;
      event.preventDefault();
      if (!event.repeat) open();
    };
    window.addEventListener("keydown", onKeyDown);
    return () => window.removeEventListener("keydown", onKeyDown);
  }, [open]);

  const dialog =
    request === null || !connected ? null : (
      <PreferencesDialog key={request} client={client} canEdit={canEdit} onClose={() => setRequest(null)} />
    );
  return { open, dialog };
}
