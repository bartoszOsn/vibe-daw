// Browser-mode FilePicker (T-033, T-034): a modal dialog with an absolute path field. usePathInputPicker()
// returns the picker plus the dialog element to render; each pick opens the dialog and resolves with the
// entered path (trimmed) on the action button / Enter, or null on Cancel / Escape. One dialog at a time: a new
// request cancels an open one.
import { type ReactNode, useEffect, useMemo, useRef, useState } from "react";
import { DialogFrame } from "./DialogFrame";
import { AUDIO_FILE_EXTENSIONS, type FilePicker, PROJECT_FOLDER_EXTENSION } from "./filePicker";

interface PathDialogText {
  title: string;
  fieldLabel: string;
  action: string;
  placeholder: string;
  hint: string;
}

const AUDIO_TEXT: PathDialogText = {
  title: "Import audio",
  fieldLabel: "Audio file path",
  action: "Import",
  placeholder: "/home/me/Samples/kick.wav",
  hint: `Absolute path of a ${AUDIO_FILE_EXTENSIONS.map((ext) => `.${ext}`).join(", ")} file on the computer running the engine.`,
};

const PROJECT_HINT = `Absolute path of the project folder (ending in .${PROJECT_FOLDER_EXTENSION}) on the computer running the engine.`;
const PROJECT_PLACEHOLDER = `/home/me/Music/My Song.${PROJECT_FOLDER_EXTENSION}`;

const OPEN_TEXT: PathDialogText = {
  title: "Open project",
  fieldLabel: "Project folder",
  action: "Open",
  placeholder: PROJECT_PLACEHOLDER,
  hint: PROJECT_HINT,
};

const SAVE_AS_TEXT: PathDialogText = {
  title: "Save project as",
  fieldLabel: "Project folder",
  action: "Save",
  placeholder: PROJECT_PLACEHOLDER,
  hint: PROJECT_HINT,
};

function PathInputDialog({
  text,
  initialPath,
  onDone,
}: {
  text: PathDialogText;
  initialPath: string;
  onDone: (path: string | null) => void;
}) {
  const [path, setPath] = useState(initialPath);
  const inputRef = useRef<HTMLInputElement>(null);
  useEffect(() => {
    inputRef.current?.select();
  }, []);
  const trimmed = path.trim();
  return (
    <DialogFrame
      title={text.title}
      description={text.hint}
      onCancel={() => onDone(null)}
      onSubmit={() => {
        if (trimmed !== "") onDone(trimmed);
      }}
    >
      <label className="dialog-field">
        <span>{text.fieldLabel}</span>
        <input
          ref={inputRef}
          type="text"
          value={path}
          onChange={(event) => setPath(event.target.value)}
          placeholder={text.placeholder}
          spellCheck={false}
          autoComplete="off"
          // Opening the dialog is the request to type a path.
          autoFocus
        />
      </label>
      <div className="dialog-buttons">
        <button type="button" onClick={() => onDone(null)}>
          Cancel
        </button>
        <button type="submit" className="dialog-primary" disabled={trimmed === ""}>
          {text.action}
        </button>
      </div>
    </DialogFrame>
  );
}

type PathKind = "audio" | "project";

interface PathRequest {
  /** Unique per request: the dialog is remounted for each one, so no text carries over from a replaced one. */
  id: number;
  kind: PathKind;
  text: PathDialogText;
  /** Path shown first (the current project folder for Save As); "" = the last path of this kind. */
  suggested: string;
  resolve: (path: string | null) => void;
}

export function usePathInputPicker(): { picker: FilePicker; dialog: ReactNode } {
  const [request, setRequest] = useState<PathRequest | null>(null);
  // The last entered path per kind is offered again, so importing several files from one folder is quick.
  const [lastPaths, setLastPaths] = useState<Record<PathKind, string>>({ audio: "", project: "" });

  const nextId = useRef(0);

  const picker = useMemo<FilePicker>(() => {
    const ask = (kind: PathKind, text: PathDialogText, suggested: string): Promise<string | null> =>
      new Promise<string | null>((resolve) => {
        nextId.current += 1;
        const id = nextId.current;
        setRequest((previous) => {
          previous?.resolve(null);
          return { id, kind, text, suggested, resolve };
        });
      });
    return {
      pickAudioFile: () => ask("audio", AUDIO_TEXT, ""),
      pickProjectToOpen: () => ask("project", OPEN_TEXT, ""),
      pickProjectSaveLocation: (suggestedPath) => ask("project", SAVE_AS_TEXT, suggestedPath ?? ""),
    };
  }, []);

  const dialog =
    request === null ? null : (
      <PathInputDialog
        key={request.id}
        text={request.text}
        initialPath={request.suggested !== "" ? request.suggested : lastPaths[request.kind]}
        onDone={(path) => {
          request.resolve(path);
          if (path !== null) setLastPaths((paths) => ({ ...paths, [request.kind]: path }));
          setRequest(null);
        }}
      />
    );
  return { picker, dialog };
}
