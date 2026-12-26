// The text field that replaces a control's number while a value is typed (T-161). Enter applies the text, Escape
// cancels; leaving the field applies it too, as in the tempo field, also when the field disappears before it loses the
// focus (T-169): a press on a drum pad shows another drum at once. A text for a project that was replaced meanwhile is
// not sent, because the ids may repeat in the new one. A refused text stays in the field with the
// reason below it. The field opens at once on a click; when that click turns out to be the first half of a
// double-click, the second half lands in the field and restores the default instead.
import { useContext, useId, useLayoutEffect, useRef, useState } from "react";
import { createPortal } from "react-dom";
import { ProjectReplacementContext } from "../engine/projectReplacement";
import { placeNextTo } from "./placeNextTo";

/** Applies a typed text; resolves, once the engine has answered, to null or to the reason why it was refused. */
export type TextHandler = (text: string) => Promise<string | null>;

/** The reason a text was refused, under the field and outside every scrolling or clipping parent. */
function Refusal({ id, message, field }: { id: string; message: string; field: HTMLElement }) {
  const ref = useRef<HTMLDivElement>(null);
  useLayoutEffect(() => {
    const place = (): void => {
      if (ref.current !== null) placeNextTo(ref.current, field);
    };
    place();
    window.addEventListener("scroll", place, true);
    window.addEventListener("resize", place);
    return () => {
      window.removeEventListener("scroll", place, true);
      window.removeEventListener("resize", place);
    };
  }, [field, message]);
  return createPortal(
    <div ref={ref} id={id} role="alert" className="number-field-refusal">
      {message}
    </div>,
    document.body,
  );
}

export function NumberField({
  label,
  initial,
  onText,
  onRefused,
  onReset,
  onClose,
}: {
  label: string;
  initial: string;
  onText: TextHandler;
  /** Reports a refusal that the field cannot show itself, because it was left or closes. */
  onRefused: (message: string) => void;
  /** The field was opened by a double-click: restore the default (the field closes). */
  onReset: () => void;
  /** Closes the field; `restoreFocus` is false when the user moved the focus elsewhere. */
  onClose: (restoreFocus: boolean) => void;
}) {
  const inputRef = useRef<HTMLInputElement>(null);
  const [refusal, setRefusal] = useState<{ message: string; field: HTMLElement } | null>(null);
  const messageId = useId();
  /** Enter and Escape end editing before the blur that follows, so the blur must not apply again. */
  const done = useRef(false);
  const busy = useRef(false);
  const edited = useRef(false);
  const projectReplacements = useContext(ProjectReplacementContext);
  const [openedAt] = useState(projectReplacements);
  /** The press that may complete a double-click begun on the number: only the first one in the field. */
  const firstPress = useRef(true);
  const completesDoubleClick = useRef(false);
  useLayoutEffect(() => {
    inputRef.current?.focus();
    inputRef.current?.select();
  }, []);

  const close = (restoreFocus: boolean): void => {
    if (done.current) return;
    done.current = true;
    onClose(restoreFocus);
  };
  const apply = async (field: HTMLInputElement): Promise<void> => {
    if (done.current || busy.current) return;
    // The shown text is rounded: leaving it as it is must not change the value.
    if (!edited.current) {
      close(document.activeElement === field);
      return;
    }
    const wasReplaced = (): boolean => projectReplacements() !== openedAt;
    const notSet = `Another project or version was opened, so ${label} was not set.`;
    if (wasReplaced()) {
      close(document.activeElement === field);
      onRefused(notSet);
      return;
    }
    busy.current = true;
    const reason = await onText(field.value);
    busy.current = false;
    const focused = document.activeElement === field;
    if (wasReplaced()) {
      // Sent before the news arrived, but the news came before the answer: the new project got the command.
      close(focused);
      onRefused(
        reason === null
          ? `Another project or version was opened at the same moment and may have got the typed value of ${label}: check it there.`
          : notSet,
      );
    } else if (reason === null) {
      close(focused);
    } else if (focused) {
      setRefusal({ message: reason, field });
      field.select();
    } else if (!done.current) {
      close(false);
      onRefused(reason);
    }
  };

  // React reports no blur for an element that it removes.
  const applyLatest = useRef(apply);
  useLayoutEffect(() => {
    applyLatest.current = apply;
  });
  useLayoutEffect(() => {
    const field = inputRef.current;
    return () => {
      if (field !== null && edited.current) void applyLatest.current(field);
    };
  }, []);

  return (
    <>
      <input
        ref={inputRef}
        type="text"
        className="number-field"
        aria-label={`${label} value`}
        aria-invalid={refusal !== null}
        aria-describedby={refusal === null ? undefined : messageId}
        defaultValue={initial}
        spellCheck={false}
        autoComplete="off"
        onChange={() => {
          edited.current = true;
          setRefusal(null);
        }}
        onBlur={(event) => void apply(event.currentTarget)}
        onKeyDown={(event) => {
          if (event.key !== "Enter" && event.key !== "Escape") return;
          event.preventDefault();
          event.stopPropagation();
          if (event.repeat) return;
          if (event.key === "Escape") close(true);
          else void apply(event.currentTarget);
        }}
        onContextMenu={(event) => event.stopPropagation()} // the text menu, not the track's
        onMouseDown={(event) => {
          completesDoubleClick.current = firstPress.current && event.detail === 2;
          firstPress.current = false;
          if (completesDoubleClick.current) event.preventDefault(); // no word selection
        }}
        onDoubleClick={() => {
          if (!completesDoubleClick.current) return;
          close(true);
          onReset();
        }}
      />
      {refusal === null ? null : <Refusal id={messageId} message={refusal.message} field={refusal.field} />}
    </>
  );
}
