// Browser-mode AudioFilePicker (T-033): a modal dialog with an absolute path field. usePathInputPicker()
// returns the picker plus the dialog element to render; pickAudioFile() opens the dialog and resolves with
// the entered path (trimmed) on Import / Enter, or null on Cancel / Escape.
import { type ReactNode, useCallback, useEffect, useId, useMemo, useRef, useState } from "react";
import { AUDIO_FILE_EXTENSIONS, type AudioFilePicker } from "./filePicker";

function PathInputDialog({
  initialPath,
  onDone,
}: {
  initialPath: string;
  onDone: (path: string | null) => void;
}) {
  const titleId = useId();
  const hintId = useId();
  const [path, setPath] = useState(initialPath);
  const inputRef = useRef<HTMLInputElement>(null);
  useEffect(() => {
    inputRef.current?.select();
  }, []);
  const trimmed = path.trim();
  return (
    <div className="dialog-backdrop" onPointerDown={() => onDone(null)}>
      <form
        className="dialog"
        role="dialog"
        aria-modal="true"
        aria-labelledby={titleId}
        aria-describedby={hintId}
        onPointerDown={(event) => event.stopPropagation()}
        onKeyDown={(event) => {
          // Keys typed here are not shortcuts for the arrangement (Delete, Space, +/-).
          event.stopPropagation();
          if (event.key === "Escape") {
            event.preventDefault();
            onDone(null);
          }
        }}
        onSubmit={(event) => {
          event.preventDefault();
          if (trimmed !== "") onDone(trimmed);
        }}
      >
        <h2 className="dialog-title" id={titleId}>
          Import audio
        </h2>
        <label className="dialog-field">
          <span>Audio file path</span>
          <input
            ref={inputRef}
            type="text"
            value={path}
            onChange={(event) => setPath(event.target.value)}
            placeholder="/home/me/Samples/kick.wav"
            spellCheck={false}
            autoComplete="off"
            // Opening the dialog is the request to type a path.
            autoFocus
          />
        </label>
        <p className="dialog-hint" id={hintId}>
          Absolute path of a {AUDIO_FILE_EXTENSIONS.map((ext) => `.${ext}`).join(", ")} file on the computer
          running the engine.
        </p>
        <div className="dialog-buttons">
          <button type="button" onClick={() => onDone(null)}>
            Cancel
          </button>
          <button type="submit" className="dialog-primary" disabled={trimmed === ""}>
            Import
          </button>
        </div>
      </form>
    </div>
  );
}

export function usePathInputPicker(): { picker: AudioFilePicker; dialog: ReactNode } {
  // The pending request's resolver; a new request cancels an open one.
  const [request, setRequest] = useState<{ resolve: (path: string | null) => void } | null>(null);
  // The last entered path is offered again, so importing several files from one folder is quick.
  const [lastPath, setLastPath] = useState("");

  const picker = useMemo<AudioFilePicker>(
    () => ({
      pickAudioFile: () =>
        new Promise<string | null>((resolve) => {
          setRequest((previous) => {
            previous?.resolve(null);
            return { resolve };
          });
        }),
    }),
    [],
  );

  const done = useCallback(
    (path: string | null): void => {
      request?.resolve(path);
      if (path !== null) setLastPath(path);
      setRequest(null);
    },
    [request],
  );

  const dialog = request === null ? null : <PathInputDialog initialPath={lastPath} onDone={done} />;
  return { picker, dialog };
}
