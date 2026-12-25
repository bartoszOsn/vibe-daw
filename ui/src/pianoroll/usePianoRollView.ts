// Zoom and scroll of the piano roll: view-only state like the arrangement's zoom (ADR-041). Scrolling is
// native. On opening, the clip's bars fill the width and the view is scrolled to its notes.
import type { Clip, Note } from "@vibe-daw/schema";
import {
  type RefObject,
  type UIEvent,
  useCallback,
  useEffect,
  useLayoutEffect,
  useRef,
  useState,
} from "react";
import { anchoredScrollLeft, clampZoom, zoomLimits } from "../arrangement/timeline";
import type { ElementSize } from "../layout/useElementSize";
import { KEYS_WIDTH, RULER_HEIGHT } from "./pianoRollLayout";
import {
  type BeatRange,
  fitPixelsPerBeat,
  initialScrollLeft,
  initialScrollTop,
  pitchSpan,
  rowHeightLimits,
  stepRowHeight,
} from "./pianoRollMath";

/** Wheel delta (px) that zooms by a factor of two (one notch of a standard mouse wheel), as in the arrangement. */
const WHEEL_PX_PER_ZOOM_STEP = 100;

interface View {
  pixelsPerBeat: number;
  rowHeight: number;
  /** True once the view was fitted and scrolled to the clip's notes. */
  opened: boolean;
}

interface ScrollOffset {
  left: number;
  top: number;
}

export interface PianoRollView extends View {
  scrollLeft: number;
  /** Zoom around a pointer position, or around the view centre without one. */
  zoomHorizontally: (factor: number, clientX: number | null, clientY: number | null) => void;
  zoomVertically: (direction: 1 | -1, clientX: number | null, clientY: number | null) => void;
  onScroll: (event: UIEvent<HTMLElement>) => void;
}

export function usePianoRollView({
  scrollRef,
  size,
  clip,
  notes,
  range,
  fitRequest,
}: {
  /** The scroll container (keyboard, ruler and note area). */
  scrollRef: RefObject<HTMLElement | null>;
  /** Its measured size: the view is fitted once it has one. */
  size: ElementSize;
  clip: Clip;
  /** The notes to scroll to; null while they are loading. */
  notes: readonly Note[] | null;
  /** The shown song beats. */
  range: BeatRange;
  /** The view is fitted on opening and again whenever this number changes. */
  fitRequest: number;
}): PianoRollView {
  const [view, setView] = useState<View>({
    pixelsPerBeat: zoomLimits.initial,
    rowHeight: rowHeightLimits.initial,
    opened: false,
  });
  const [scrollLeft, setScrollLeft] = useState(0);
  // Latest view (also between a zoom step and the next render) and the scroll offset still to be applied
  // once the content has its new size.
  const viewRef = useRef(view);
  const pendingScroll = useRef<ScrollOffset | null>(null);
  // Incremented by every view change, so the layout effect applying pendingScroll always runs.
  const [viewSequence, setViewSequence] = useState(0);
  const fitted = useRef<number | null>(null);

  const applyView = useCallback((next: View, scroll: ScrollOffset) => {
    viewRef.current = next;
    pendingScroll.current = scroll;
    setView(next);
    setScrollLeft(scroll.left);
    setViewSequence((sequence) => sequence + 1);
  }, []);

  // On opening (once the notes are known) and on request: fit the clip's bars to the width and scroll to its notes.
  useLayoutEffect(() => {
    const element = scrollRef.current;
    if (fitted.current === fitRequest || notes === null || element === null) return;
    const width = element.clientWidth - KEYS_WIDTH;
    const height = element.clientHeight - RULER_HEIGHT;
    if (width <= 0 || height <= 0) return;
    fitted.current = fitRequest;
    const pixelsPerBeat = fitPixelsPerBeat(range, width);
    const rowHeight = viewRef.current.rowHeight;
    applyView(
      { pixelsPerBeat, rowHeight, opened: true },
      {
        left: initialScrollLeft(clip, notes, range, pixelsPerBeat, width),
        top: initialScrollTop(pitchSpan(notes), rowHeight, height),
      },
    );
  }, [scrollRef, clip, notes, range, fitRequest, applyView, size]);

  // Apply the pending scroll offset after the content got its new size.
  useLayoutEffect(() => {
    const element = scrollRef.current;
    const pending = pendingScroll.current;
    if (element === null || pending === null) return;
    pendingScroll.current = null;
    element.scrollLeft = pending.left;
    element.scrollTop = pending.top;
  }, [scrollRef, viewSequence]);

  /** Changes the zoom, keeping the beat and pitch under the anchor (px inside the note area's view) in place. */
  const zoomTo = useCallback(
    (next: View, anchorX: number, anchorY: number) => {
      const element = scrollRef.current;
      if (element === null) return;
      const previous = viewRef.current;
      if (next.pixelsPerBeat === previous.pixelsPerBeat && next.rowHeight === previous.rowHeight) return;
      const base = pendingScroll.current ?? { left: element.scrollLeft, top: element.scrollTop };
      applyView(next, {
        left: anchoredScrollLeft(anchorX, base.left, previous.pixelsPerBeat, next.pixelsPerBeat),
        top: anchoredScrollLeft(anchorY, base.top, previous.rowHeight, next.rowHeight),
      });
    },
    [scrollRef, applyView],
  );

  /** Anchor in view px for a pointer position, or the view centre without one. */
  const anchorAt = useCallback(
    (clientX: number | null, clientY: number | null): [number, number] => {
      const element = scrollRef.current;
      if (element === null) return [0, 0];
      const box = element.getBoundingClientRect();
      const width = Math.max(0, element.clientWidth - KEYS_WIDTH);
      const height = Math.max(0, element.clientHeight - RULER_HEIGHT);
      const x = clientX === null ? width / 2 : clientX - box.left - element.clientLeft - KEYS_WIDTH;
      const y = clientY === null ? height / 2 : clientY - box.top - element.clientTop - RULER_HEIGHT;
      return [Math.min(Math.max(x, 0), width), Math.min(Math.max(y, 0), height)];
    },
    [scrollRef],
  );

  const zoomHorizontally = useCallback(
    (factor: number, clientX: number | null, clientY: number | null) => {
      const current = viewRef.current;
      const [x, y] = anchorAt(clientX, clientY);
      zoomTo({ ...current, pixelsPerBeat: clampZoom(current.pixelsPerBeat * factor) }, x, y);
    },
    [anchorAt, zoomTo],
  );

  const zoomVertically = useCallback(
    (direction: 1 | -1, clientX: number | null, clientY: number | null) => {
      const current = viewRef.current;
      const [x, y] = anchorAt(clientX, clientY);
      zoomTo({ ...current, rowHeight: stepRowHeight(current.rowHeight, direction) }, x, y);
    },
    [anchorAt, zoomTo],
  );

  // Ctrl+wheel zooms horizontally, Alt+wheel vertically, both around the mouse. Registered natively
  // because React's wheel listener is passive and the browser's page zoom must be prevented.
  useEffect(() => {
    const element = scrollRef.current;
    if (element === null) return;
    const onWheel = (event: WheelEvent): void => {
      if (event.deltaY === 0 || (!event.ctrlKey && !event.altKey)) return;
      event.preventDefault();
      if (event.ctrlKey) {
        const unit =
          event.deltaMode === WheelEvent.DOM_DELTA_LINE
            ? WHEEL_PX_PER_ZOOM_STEP / 3
            : event.deltaMode === WheelEvent.DOM_DELTA_PAGE
              ? 8 * WHEEL_PX_PER_ZOOM_STEP
              : 1;
        const steps = Math.max(-2, Math.min(2, (-event.deltaY * unit) / WHEEL_PX_PER_ZOOM_STEP));
        zoomHorizontally(2 ** steps, event.clientX, event.clientY);
      } else {
        zoomVertically(event.deltaY < 0 ? 1 : -1, event.clientX, event.clientY);
      }
    };
    element.addEventListener("wheel", onWheel, { passive: false });
    return () => element.removeEventListener("wheel", onWheel);
  }, [scrollRef, zoomHorizontally, zoomVertically]);

  const onScroll = useCallback((event: UIEvent<HTMLElement>) => {
    if (pendingScroll.current !== null) return; // a zoom offset is about to be applied
    setScrollLeft(event.currentTarget.scrollLeft);
  }, []);

  return { ...view, scrollLeft, zoomHorizontally, zoomVertically, onScroll };
}
