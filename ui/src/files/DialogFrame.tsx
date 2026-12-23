// Modal in-app dialog frame (T-033, T-034): backdrop, labelled form, Escape / click outside cancels. Never
// window.confirm or window.prompt: those block the WebView and look foreign.
//
// Focus trap: Tab and Shift+Tab cycle through the dialog's controls, focus that lands outside the dialog is
// moved back into it, and keys pressed while focus is outside (e.g. on the page body) never reach the app's
// global shortcuts (Ctrl+Z, Space, Delete ...) behind the modal.
import { type ReactNode, useEffect, useId, useRef } from "react";

const FOCUSABLE =
  'button:not([disabled]), input:not([disabled]), select:not([disabled]), textarea:not([disabled]), [href], [tabindex]:not([tabindex="-1"])';

function focusableIn(container: HTMLElement): HTMLElement[] {
  return Array.from(container.querySelectorAll<HTMLElement>(FOCUSABLE));
}

export function DialogFrame({
  title,
  description,
  role = "dialog",
  className = "dialog",
  onCancel,
  onSubmit,
  children,
}: {
  title: string;
  /** Hint shown below the title; also the dialog's accessible description. */
  description: ReactNode;
  role?: "dialog" | "alertdialog";
  /** Class of the dialog form (default "dialog"; larger dialogs add their own). */
  className?: string;
  onCancel: () => void;
  onSubmit: () => void;
  children: ReactNode;
}) {
  const titleId = useId();
  const descriptionId = useId();
  const formRef = useRef<HTMLFormElement>(null);
  const cancelRef = useRef(onCancel);
  useEffect(() => {
    cancelRef.current = onCancel;
  });

  useEffect(() => {
    const form = formRef.current;
    if (form === null) return;
    const isInside = (target: EventTarget | null): boolean => target instanceof Node && form.contains(target);
    const focusInside = (): void => {
      (focusableIn(form)[0] ?? form).focus();
    };
    // Controls with autoFocus already have focus; otherwise start inside the dialog.
    if (!isInside(document.activeElement)) focusInside();

    const onFocusIn = (event: FocusEvent): void => {
      if (!isInside(event.target)) focusInside();
    };
    // Capture phase on window runs before every other keydown listener, so nothing behind the modal sees
    // a key pressed while focus is outside the dialog.
    const onKeyDown = (event: KeyboardEvent): void => {
      if (isInside(event.target)) return;
      event.stopPropagation();
      if (event.key === "Escape") {
        event.preventDefault();
        cancelRef.current();
        return;
      }
      if (event.ctrlKey || event.metaKey || event.key === "Tab") event.preventDefault();
      focusInside();
    };
    document.addEventListener("focusin", onFocusIn);
    window.addEventListener("keydown", onKeyDown, true);
    return () => {
      document.removeEventListener("focusin", onFocusIn);
      window.removeEventListener("keydown", onKeyDown, true);
    };
  }, []);

  return (
    <div className="dialog-backdrop" onPointerDown={onCancel}>
      <form
        ref={formRef}
        className={className}
        role={role}
        aria-modal="true"
        aria-labelledby={titleId}
        aria-describedby={descriptionId}
        // Focusable itself, so a click on the dialog's text keeps focus inside the dialog.
        tabIndex={-1}
        onPointerDown={(event) => event.stopPropagation()}
        onKeyDown={(event) => {
          // Keys typed here are not shortcuts for the rest of the app (Space, Delete, +/-, Ctrl+Z ...).
          event.stopPropagation();
          if (event.key === "Escape") {
            event.preventDefault();
            onCancel();
            return;
          }
          if (event.key === "Tab") {
            const controls = focusableIn(event.currentTarget);
            if (controls.length === 0) {
              event.preventDefault();
              return;
            }
            const first = controls[0];
            const last = controls[controls.length - 1];
            const active = document.activeElement;
            if (event.shiftKey && (active === first || active === event.currentTarget)) {
              event.preventDefault();
              last?.focus();
            } else if (!event.shiftKey && active === last) {
              event.preventDefault();
              first?.focus();
            }
          }
        }}
        onSubmit={(event) => {
          event.preventDefault();
          onSubmit();
        }}
      >
        <h2 className="dialog-title" id={titleId}>
          {title}
        </h2>
        <p className="dialog-hint" id={descriptionId}>
          {description}
        </p>
        {children}
      </form>
    </div>
  );
}
