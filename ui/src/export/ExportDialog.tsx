// File > Export Audio… (T-085, Ctrl/Cmd+Shift+R): a modal dialog for export.audio. Format (WAV or MP3), sample
// rate, bit depth + dither (WAV) or bit rate + title/artist (MP3), range (song, loop or custom beats), normalize and
// the output file: a path field (default: next to the project folder, named after the project) plus, in the
// desktop app, "Browse…" for the native save dialog (window.vibeNative.chooseExportLocation). While the engine
// renders, an indeterminate progress bar is shown (export.audio sends no progress); afterwards the path, length and
// peak of the written file, or the engine's error. Only the chosen format's parameters are sent (ADR-103). The
// export changes nothing in the project, so nothing else in the UI reacts to it.
import type { AudioExportBitDepth, ExportAudioResult, Project } from "@vibe-daw/schema";
import { type ReactNode, useCallback, useEffect, useRef, useState } from "react";
import type { EngineClient } from "../engine/rpcClient";
import { DialogFrame } from "../files/DialogFrame";
import { type ExportFilePicker, nativeExportFilePicker } from "../files/filePicker";
import { isEditableTarget } from "../keyboard/isEditableTarget";
import {
  defaultExportPath,
  defaultExportSettings,
  describeExportResult,
  EXPORT_BITRATES,
  EXPORT_SAMPLE_RATES,
  type ExportBitrate,
  type ExportRangeKind,
  type ExportSampleRate,
  type ExportSettings,
  exportParams,
  nonFiniteWarning,
  withExportExtension,
} from "./exportSettings";

type Phase =
  | { kind: "editing"; error: string | null }
  | { kind: "exporting" }
  | { kind: "done"; result: ExportAudioResult; warning: string | null };

const BIT_DEPTHS: readonly { value: AudioExportBitDepth; label: string }[] = [
  { value: "16", label: "16-bit" },
  { value: "24", label: "24-bit" },
  { value: "32f", label: "32-bit float" },
];

const RANGES: readonly { value: ExportRangeKind; label: string }[] = [
  { value: "song", label: "Whole song" },
  { value: "loop", label: "Loop range" },
  { value: "custom", label: "Custom" },
];

function errorText(reason: unknown): string {
  return reason instanceof Error ? reason.message : String(reason);
}

function ExportDialog({
  client,
  initial,
  picker,
  onSettings,
  onClose,
}: {
  client: EngineClient;
  initial: ExportSettings;
  picker: ExportFilePicker | null;
  /** The settings as they are now (kept for the next time the dialog opens). */
  onSettings: (settings: ExportSettings) => void;
  onClose: () => void;
}) {
  const [settings, setSettings] = useState(initial);
  const [phase, setPhase] = useState<Phase>({ kind: "editing", error: null });
  const exporting = phase.kind === "exporting";
  const mounted = useRef(true);
  useEffect(() => {
    mounted.current = true;
    return () => {
      mounted.current = false;
    };
  }, []);

  // The latest settings, so an update that arrives later (Browse… resolves after the native dialog) merges into
  // the settings as they are then, not as they were when it started.
  const latestSettings = useRef(settings);
  const pathField = useRef<HTMLInputElement>(null);
  // Set when an export fails: the controls were disabled while it ran, so focus fell out of the dialog.
  const focusPathAfterError = useRef(false);
  useEffect(() => {
    if (exporting || !focusPathAfterError.current) return;
    focusPathAfterError.current = false;
    pathField.current?.focus();
  }, [exporting, phase]);

  const update = (change: Partial<ExportSettings>): void => {
    const next = { ...latestSettings.current, ...change };
    latestSettings.current = next;
    setSettings(next);
    onSettings(next);
    // Editing after a result or an error starts over.
    setPhase((current) =>
      current.kind !== "editing" || current.error !== null ? { kind: "editing", error: null } : current,
    );
  };

  const submit = (): void => {
    if (exporting) return;
    if (phase.kind === "done") {
      onClose();
      return;
    }
    const checked = exportParams(settings);
    if (!checked.ok) {
      setPhase({ kind: "editing", error: checked.error });
      return;
    }
    setPhase({ kind: "exporting" });
    // No timeout: a long song can take a while to render; a lost connection still rejects the call.
    client.call("export.audio", checked.params, { timeoutMs: 0 }).then(
      (result) => {
        if (mounted.current) setPhase({ kind: "done", result, warning: nonFiniteWarning(result) });
      },
      (reason: unknown) => {
        if (!mounted.current) return;
        focusPathAfterError.current = true;
        setPhase({ kind: "editing", error: `Export failed: ${errorText(reason)}` });
      },
    );
  };

  const browse = (): void => {
    if (picker === null) return;
    const suggested = settings.path.trim();
    picker.pickExportLocation(suggested === "" ? null : suggested, settings.format).then(
      (path) => {
        if (path !== null && mounted.current) update({ path });
      },
      (reason: unknown) => {
        if (mounted.current)
          setPhase({ kind: "editing", error: `Could not open the save dialog: ${errorText(reason)}` });
      },
    );
  };

  const wav = settings.format === "wav";
  const disabled = exporting;
  return (
    <DialogFrame
      title="Export audio"
      description="Renders the master output to a file, faster than real time. The project is not changed."
      className="dialog export-dialog"
      // The engine finishes the export anyway; the dialog stays so its result is not lost.
      onCancel={() => {
        if (!exporting) onClose();
      }}
      onSubmit={submit}
    >
      <fieldset className="export-group" disabled={disabled}>
        <legend>Format</legend>
        <div className="export-row">
          {(["wav", "mp3"] as const).map((format) => (
            <label key={format} className="export-choice">
              <input
                type="radio"
                name="export-format"
                value={format}
                checked={settings.format === format}
                onChange={() => update({ format, path: withExportExtension(settings.path, format) })}
              />
              {format.toUpperCase()}
            </label>
          ))}
        </div>
        <div className="export-grid">
          <label className="dialog-field">
            <span>Sample rate</span>
            <select
              value={settings.sampleRate}
              onChange={(event) => update({ sampleRate: Number(event.target.value) as ExportSampleRate })}
            >
              {EXPORT_SAMPLE_RATES.map((rate) => (
                <option key={rate} value={rate}>
                  {`${String(rate / 1000)} kHz`}
                </option>
              ))}
            </select>
          </label>
          {wav ? (
            <>
              <label className="dialog-field">
                <span>Bit depth</span>
                <select
                  value={settings.bitDepth}
                  onChange={(event) => update({ bitDepth: event.target.value as AudioExportBitDepth })}
                >
                  {BIT_DEPTHS.map((depth) => (
                    <option key={depth.value} value={depth.value}>
                      {depth.label}
                    </option>
                  ))}
                </select>
              </label>
              <label className="export-check" title="TPDF dither before reducing to 16 or 24 bits">
                <input
                  type="checkbox"
                  checked={settings.bitDepth !== "32f" && settings.dither}
                  disabled={settings.bitDepth === "32f"}
                  onChange={(event) => update({ dither: event.target.checked })}
                />
                Dither
              </label>
            </>
          ) : (
            <>
              <label className="dialog-field">
                <span>Bit rate</span>
                <select
                  value={settings.bitrate}
                  onChange={(event) => update({ bitrate: Number(event.target.value) as ExportBitrate })}
                >
                  {EXPORT_BITRATES.map((bitrate) => (
                    <option key={bitrate} value={bitrate}>
                      {`${String(bitrate)} kbps`}
                    </option>
                  ))}
                </select>
              </label>
              <label className="dialog-field">
                <span>Title</span>
                <input
                  type="text"
                  value={settings.title}
                  maxLength={256}
                  onChange={(event) => update({ title: event.target.value })}
                  autoComplete="off"
                />
              </label>
              <label className="dialog-field">
                <span>Artist</span>
                <input
                  type="text"
                  value={settings.artist}
                  maxLength={256}
                  onChange={(event) => update({ artist: event.target.value })}
                  autoComplete="off"
                />
              </label>
            </>
          )}
        </div>
      </fieldset>

      <fieldset className="export-group" disabled={disabled}>
        <legend>Range</legend>
        <div className="export-row">
          {RANGES.map((range) => (
            <label key={range.value} className="export-choice">
              <input
                type="radio"
                name="export-range"
                value={range.value}
                checked={settings.range === range.value}
                onChange={() => update({ range: range.value })}
              />
              {range.label}
            </label>
          ))}
        </div>
        {settings.range === "custom" ? (
          <div className="export-grid">
            <label className="dialog-field">
              <span>Start (beats)</span>
              <input
                type="number"
                min={0}
                step="any"
                value={settings.start}
                onChange={(event) => update({ start: event.target.value })}
              />
            </label>
            <label className="dialog-field">
              <span>End (beats)</span>
              <input
                type="number"
                min={0}
                step="any"
                value={settings.end}
                onChange={(event) => update({ end: event.target.value })}
              />
            </label>
          </div>
        ) : null}
        <label className="export-check">
          <input
            type="checkbox"
            checked={settings.normalize}
            onChange={(event) => update({ normalize: event.target.checked })}
          />
          Normalize (peak -0.1 dBFS)
        </label>
      </fieldset>

      <div className="export-path">
        <label className="dialog-field">
          <span>Output file</span>
          <input
            ref={pathField}
            type="text"
            value={settings.path}
            disabled={disabled}
            onChange={(event) => update({ path: event.target.value })}
            placeholder={wav ? "/home/me/Music/My Song.wav" : "/home/me/Music/My Song.mp3"}
            spellCheck={false}
            autoComplete="off"
          />
        </label>
        {picker === null ? null : (
          <button type="button" disabled={disabled} onClick={browse}>
            Browse…
          </button>
        )}
      </div>

      {phase.kind === "exporting" ? (
        <div className="export-progress" role="status">
          <progress aria-label="Exporting" />
          <span>Exporting…</span>
        </div>
      ) : phase.kind === "done" ? (
        <div className="export-result" role="status" aria-label="Export result">
          <p>
            Exported to <code className="export-result-path">{phase.result.path}</code>
          </p>
          <p>{describeExportResult(phase.result)}</p>
          {phase.warning === null ? null : <p className="export-warning">{phase.warning}</p>}
        </div>
      ) : phase.error !== null ? (
        <p className="export-error" role="alert">
          {phase.error}
        </p>
      ) : null}

      <div className="dialog-buttons">
        {phase.kind === "done" ? (
          <>
            <button type="button" onClick={() => setPhase({ kind: "editing", error: null })}>
              Export again
            </button>
            <button type="submit" className="dialog-primary" autoFocus>
              Close
            </button>
          </>
        ) : (
          <>
            <button type="button" disabled={exporting} onClick={onClose}>
              Cancel
            </button>
            <button type="submit" className="dialog-primary" disabled={exporting}>
              Export
            </button>
          </>
        )}
      </div>
    </DialogFrame>
  );
}

/** True for Ctrl/Cmd+Shift+R (Ableton Live's "Export Audio/Video"). */
export function isExportShortcut(event: KeyboardEvent): boolean {
  return (
    (event.ctrlKey || event.metaKey) && event.shiftKey && !event.altKey && event.key.toLowerCase() === "r"
  );
}

/** Settings for a newly opened dialog: those of the last one (its path only for the same project), else defaults. */
function initialSettings(
  project: Project,
  last: { settings: ExportSettings; projectPath: string | undefined } | null,
): ExportSettings {
  if (last === null)
    return defaultExportSettings(project.loop, defaultExportPath(project.path, project.name, "wav"));
  const keepPath = last.projectPath === project.path && last.settings.path.trim() !== "";
  return {
    ...last.settings,
    path: keepPath ? last.settings.path : defaultExportPath(project.path, project.name, last.settings.format),
  };
}

/** The Export Audio dialog: `open()` shows it (File menu, Ctrl/Cmd+Shift+R), `dialog` is the element to render. */
export function useExportDialog({
  client,
  project,
  canEdit,
}: {
  client: EngineClient;
  project: Project | null;
  canEdit: boolean;
}): { open: () => void; dialog: ReactNode } {
  const [request, setRequest] = useState<{ id: number; initial: ExportSettings } | null>(null);
  const [picker] = useState(nativeExportFilePicker);
  // Settings of the last export dialog of this session.
  const last = useRef<{ settings: ExportSettings; projectPath: string | undefined } | null>(null);
  const nextId = useRef(0);
  const latest = useRef({ canEdit, project });
  useEffect(() => {
    latest.current = { canEdit, project };
  });

  const open = useCallback((): void => {
    const { canEdit: editable, project: current } = latest.current;
    if (!editable || current === null) return;
    nextId.current += 1;
    setRequest({ id: nextId.current, initial: initialSettings(current, last.current) });
  }, []);

  useEffect(() => {
    // Ctrl+Shift+R is also the browser's (and WebView2's) hard reload. It has no text-editing meaning, so it is
    // cancelled everywhere: in text fields and inside dialogs too, whose own key handlers stop the event before it
    // bubbles to the window. The capture phase on window runs before all of them.
    const blockReload = (event: KeyboardEvent): void => {
      if (isExportShortcut(event)) event.preventDefault();
    };
    // Opening the dialog only for keys that reach the window (not typed into a field, not inside another dialog).
    const onKeyDown = (event: KeyboardEvent): void => {
      if (isEditableTarget(event.target) || !isExportShortcut(event)) return;
      if (!event.repeat) open();
    };
    window.addEventListener("keydown", blockReload, true);
    window.addEventListener("keydown", onKeyDown);
    return () => {
      window.removeEventListener("keydown", blockReload, true);
      window.removeEventListener("keydown", onKeyDown);
    };
  }, [open]);

  const projectPath = project?.path;
  const dialog =
    request === null || project === null ? null : (
      <ExportDialog
        key={request.id}
        client={client}
        initial={request.initial}
        picker={picker}
        onSettings={(settings) => {
          last.current = { settings, projectPath };
        }}
        onClose={() => setRequest(null)}
      />
    );
  return { open, dialog };
}
