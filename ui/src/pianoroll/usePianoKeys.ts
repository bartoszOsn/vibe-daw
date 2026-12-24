// The mouse on the rows of the piano roll (T-170): which key lights up, and playing the piano keys. A pressed
// key sounds until the button is released anywhere, the pointer is lost, the window loses the focus or the
// piano roll goes away (NotePreview.stop, called by its owner).
//
// The state is in a small store instead of React state, so moving the mouse re-renders only the keyboard.
import {
  type PointerEvent as ReactPointerEvent,
  type RefObject,
  useCallback,
  useEffect,
  useLayoutEffect,
  useRef,
  useState,
} from "react";
import type { NotePreview } from "./notePreview";
import { RULER_HEIGHT } from "./pianoRollLayout";
import { TOP_PITCH } from "./pianoRollMath";

export interface KeyState {
  /** Pitch of the row under the mouse. */
  hovered: number | null;
  /** Pitch of the key being played. */
  pressed: number | null;
}

export class KeyStore {
  private state: KeyState = { hovered: null, pressed: null };
  private readonly listeners = new Set<() => void>();

  readonly subscribe = (listener: () => void): (() => void) => {
    this.listeners.add(listener);
    return () => this.listeners.delete(listener);
  };

  readonly getSnapshot = (): KeyState => this.state;

  set(change: Partial<KeyState>): void {
    const next = { ...this.state, ...change };
    if (next.hovered === this.state.hovered && next.pressed === this.state.pressed) return;
    this.state = next;
    for (const listener of [...this.listeners]) listener();
  }
}

interface PointerPosition {
  clientX: number;
  clientY: number;
}

export interface PianoKeys {
  store: KeyStore;
  /** For the scroll container, which holds the keys and the note area. */
  onPointerMove: (event: ReactPointerEvent<HTMLElement>) => void;
  onPointerLeave: () => void;
  /** The rows moved under a still mouse. */
  onScroll: () => void;
  /** For the keys. */
  onKeyPointerDown: (event: ReactPointerEvent<HTMLElement>) => void;
  onKeyPointerLost: (event: ReactPointerEvent<HTMLElement>) => void;
}

export function usePianoKeys({
  scrollRef,
  rowHeight,
  preview,
}: {
  scrollRef: RefObject<HTMLElement | null>;
  rowHeight: number;
  /** Null while the headphones switch is off. */
  preview: NotePreview | null;
}): PianoKeys {
  const [store] = useState(() => new KeyStore());
  const position = useRef<PointerPosition | null>(null);
  const pressedPointer = useRef<number | null>(null);

  /** Pitch of the visible row at a position; outside of the rows the nearest one (`clamp`) or null. */
  const pitchAt = useCallback(
    ({ clientX, clientY }: PointerPosition, clamp: boolean): number | null => {
      const element = scrollRef.current;
      if (element === null) return null;
      const box = element.getBoundingClientRect();
      const x = clientX - box.left - element.clientLeft;
      const y = clientY - box.top - element.clientTop - RULER_HEIGHT;
      const height = element.clientHeight - RULER_HEIGHT;
      if (!clamp && (x < 0 || x >= element.clientWidth || y < 0 || y >= height)) return null;
      const visibleY = Math.max(0, Math.min(y, height - 1));
      const row = Math.floor((visibleY + element.scrollTop) / rowHeight);
      return Math.max(0, Math.min(TOP_PITCH, TOP_PITCH - row));
    },
    [scrollRef, rowHeight],
  );

  const release = useCallback(() => {
    if (pressedPointer.current === null) return;
    pressedPointer.current = null;
    preview?.release();
    store.set({ pressed: null });
  }, [preview, store]);

  /** Lights, and while a key is pressed plays, the row at the last pointer position. */
  const update = useCallback(() => {
    const at = position.current;
    if (at === null) return;
    const pressed = pressedPointer.current === null ? null : pitchAt(at, true);
    if (pressed !== null && pressed !== store.getSnapshot().pressed) preview?.glide(pressed);
    store.set({ hovered: pitchAt(at, false), pressed });
  }, [pitchAt, preview, store]);

  // After a zoom step another row is under the mouse.
  useLayoutEffect(update, [update]);

  // On the window, so that the release is seen wherever it happens.
  useEffect(() => {
    const onPointerEnd = (event: PointerEvent): void => {
      if (event.pointerId === pressedPointer.current) release();
    };
    window.addEventListener("pointerup", onPointerEnd, true);
    window.addEventListener("pointercancel", onPointerEnd, true);
    window.addEventListener("blur", release);
    return () => {
      window.removeEventListener("pointerup", onPointerEnd, true);
      window.removeEventListener("pointercancel", onPointerEnd, true);
      window.removeEventListener("blur", release);
    };
  }, [release]);

  const onPointerMove = useCallback(
    (event: ReactPointerEvent<HTMLElement>) => {
      if (pressedPointer.current !== null) {
        if (event.pointerId !== pressedPointer.current) return;
        // Released together with another button still down: the browser reports that as a move.
        if ((event.buttons & 1) === 0) release();
      }
      position.current = { clientX: event.clientX, clientY: event.clientY };
      update();
    },
    [release, update],
  );

  const onPointerLeave = useCallback(() => {
    position.current = null;
    store.set({ hovered: null });
  }, [store]);

  const onKeyPointerDown = useCallback(
    (event: ReactPointerEvent<HTMLElement>) => {
      if (event.button !== 0 || pressedPointer.current !== null) return;
      const at = { clientX: event.clientX, clientY: event.clientY };
      const pitch = pitchAt(at, true);
      if (pitch === null) return;
      event.preventDefault();
      scrollRef.current?.focus({ preventScroll: true });
      event.currentTarget.setPointerCapture(event.pointerId);
      position.current = at;
      pressedPointer.current = event.pointerId;
      preview?.press(pitch);
      store.set({ hovered: pitch, pressed: pitch });
    },
    [pitchAt, preview, scrollRef, store],
  );

  const onKeyPointerLost = useCallback(
    (event: ReactPointerEvent<HTMLElement>) => {
      if (event.pointerId === pressedPointer.current) release();
    },
    [release],
  );

  return { store, onPointerMove, onPointerLeave, onScroll: update, onKeyPointerDown, onKeyPointerLost };
}
