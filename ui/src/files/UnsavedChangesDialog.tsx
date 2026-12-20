// "Save changes?" asked before New / Open replace a project with unsaved changes (T-034). In-app dialog,
// never window.confirm. useUnsavedChangesDialog() returns the question plus the dialog element to render.
import { type ReactNode, useCallback, useRef, useState } from "react";
import { DialogFrame } from "./DialogFrame";

/** Answer to "save changes before replacing the project?". */
export type UnsavedChoice = "save" | "discard" | "cancel";

function UnsavedChangesDialog({ name, onDone }: { name: string; onDone: (choice: UnsavedChoice) => void }) {
  return (
    <DialogFrame
      role="alertdialog"
      title="Save changes?"
      description={`"${name}" has unsaved changes. Save them before continuing?`}
      onCancel={() => onDone("cancel")}
      onSubmit={() => onDone("save")}
    >
      <div className="dialog-buttons">
        <button type="button" onClick={() => onDone("cancel")}>
          Cancel
        </button>
        <button type="button" onClick={() => onDone("discard")}>
          Don&apos;t save
        </button>
        <button type="submit" className="dialog-primary" autoFocus>
          Save
        </button>
      </div>
    </DialogFrame>
  );
}

export function useUnsavedChangesDialog(): {
  /** Asks whether to save the changes of project `name` first. A new question cancels an open one. */
  confirmUnsaved: (name: string) => Promise<UnsavedChoice>;
  dialog: ReactNode;
} {
  // `id` remounts the dialog for each question (focus starts on Save again).
  const [request, setRequest] = useState<{
    id: number;
    name: string;
    resolve: (choice: UnsavedChoice) => void;
  } | null>(null);
  const nextId = useRef(0);

  const confirmUnsaved = useCallback(
    (name: string) =>
      new Promise<UnsavedChoice>((resolve) => {
        nextId.current += 1;
        const id = nextId.current;
        setRequest((previous) => {
          previous?.resolve("cancel");
          return { id, name, resolve };
        });
      }),
    [],
  );

  const dialog =
    request === null ? null : (
      <UnsavedChangesDialog
        key={request.id}
        name={request.name}
        onDone={(choice) => {
          request.resolve(choice);
          setRequest(null);
        }}
      />
    );
  return { confirmUnsaved, dialog };
}
