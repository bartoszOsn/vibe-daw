// Piano roll (T-030): the notes of one MIDI clip in the detail panel, read-only (editing is T-031).
// Piano keyboard with note names on the left, bars.beats ruler on top, one row per MIDI pitch (127 at the
// top), notes shaded by velocity. Horizontal zoom (px/beat) and vertical zoom (row height) are view-only
// state like the arrangement's zoom (ADR-041); scrolling is native. On opening, the clip's bars fill the
// width and the view is scrolled to its notes.
//
// Coordinates: x = (song beat - range.start) * pixelsPerBeat from the left edge of the note area, where
// range.start is the bar line at or before the clip start; y = (127 - pitch) * rowHeight. The ruler shows
// song bars.beats, as in the arrangement. Everything shown comes from the engine (project snapshot and
// notes.list); nothing here changes the project.
import type { Clip, Note, Project, TimeSignature } from "@vibe-daw/schema";
import {
  type CSSProperties,
  type ReactNode,
  memo,
  useCallback,
  useEffect,
  useLayoutEffect,
  useRef,
  useState,
} from "react";
import {
  anchoredScrollLeft,
  beatsPerBar,
  beatsPerTick,
  clampZoom,
  gridSpacing,
  rulerMarks,
  zoomLimits,
} from "../arrangement/timeline";
import type { ConnectionStatus, EngineClient } from "../engine/rpcClient";
import { useElementSize } from "../layout/useElementSize";
import {
  type BeatRange,
  PITCH_COUNT,
  TOP_PITCH,
  clipBeatRange,
  fitPixelsPerBeat,
  initialScrollLeft,
  initialScrollTop,
  isBlackKey,
  noteName,
  pitchSpan,
  pitchTop,
  rowHeightLimits,
  stepRowHeight,
} from "./pianoRollMath";
import { useOpenClipNotes } from "./useOpenClipNotes";
import "./pianoRoll.css";

/** Fixed sizes in CSS px, shared with the CSS through custom properties set on the root element. */
const KEYS_WIDTH = 56;
const RULER_HEIGHT = 20;
/** Row height from which every key is labelled; below it only the C keys are. */
const LABEL_ALL_KEYS_ROW_PX = 16;
/** Smallest distance between two sixteenth-note grid lines. */
const MIN_FINE_LINE_PX = 8;
/** Wheel delta (px) that zooms by a factor of two (one notch of a standard mouse wheel), as in the arrangement. */
const WHEEL_PX_PER_ZOOM_STEP = 100;

const DEFAULT_SIGNATURE = { numerator: 4, denominator: 4 } as const;
const PITCHES_TOP_DOWN = Array.from({ length: PITCH_COUNT }, (_, index) => TOP_PITCH - index);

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

function findClip(project: Project | null, clipId: string): Clip | null {
  for (const track of project?.tracks ?? []) {
    for (const clip of track.clips) if (clip.id === clipId) return clip;
  }
  return null;
}

/** Piano keys, highest pitch first; C keys (and every key when rows are tall enough) show their name. */
const Keyboard = memo(function Keyboard({ rowHeight }: { rowHeight: number }) {
  const labelAll = rowHeight >= LABEL_ALL_KEYS_ROW_PX;
  return (
    <div className="pianoroll-keys" role="img" aria-label="Piano keyboard" data-testid="pianoroll-keys">
      {PITCHES_TOP_DOWN.map((pitch) => {
        const name = noteName(pitch);
        const black = isBlackKey(pitch);
        return (
          <div
            key={pitch}
            className={black ? "pianoroll-key pianoroll-key-black" : "pianoroll-key pianoroll-key-white"}
            data-testid={`pianoroll-key-${String(pitch)}`}
            data-pitch={pitch}
            data-note-name={name}
            data-octave-start={pitch % 12 === 0 || undefined}
            title={`${name} (${String(pitch)})`}
          >
            {labelAll || pitch % 12 === 0 ? <span className="pianoroll-key-label">{name}</span> : null}
          </div>
        );
      })}
    </div>
  );
});

/** Row backgrounds of the note area: darker rows for black keys, a stronger line under every C. */
const Rows = memo(function Rows() {
  return (
    <div className="pianoroll-rows" aria-hidden="true">
      {PITCHES_TOP_DOWN.map((pitch) => (
        <div
          key={pitch}
          className={isBlackKey(pitch) ? "pianoroll-row pianoroll-row-black" : "pianoroll-row"}
          data-octave-start={pitch % 12 === 0 || undefined}
        />
      ))}
    </div>
  );
});

const Notes = memo(function Notes({
  notes,
  offsetBeats,
  pixelsPerBeat,
  rowHeight,
}: {
  notes: readonly Note[];
  /** Song beat of the clip start minus the first shown beat. */
  offsetBeats: number;
  pixelsPerBeat: number;
  rowHeight: number;
}) {
  return (
    <>
      {notes.map((note) => {
        const style = {
          left: `${String((offsetBeats + note.start) * pixelsPerBeat)}px`,
          top: `${String(pitchTop(note.pitch, rowHeight))}px`,
          width: `${String(Math.max(note.length * pixelsPerBeat, 2))}px`,
          height: `${String(rowHeight)}px`,
          "--note-velocity": String(note.velocity / 127),
        } as CSSProperties;
        return (
          <div
            key={note.id}
            className="pianoroll-note"
            style={style}
            title={`${noteName(note.pitch)} · velocity ${String(note.velocity)}${note.muted ? " · muted" : ""}`}
            data-testid="pianoroll-note"
            data-note-id={note.id}
            data-pitch={note.pitch}
            data-start={note.start}
            data-length={note.length}
            data-velocity={note.velocity}
            data-muted={note.muted}
          />
        );
      })}
    </>
  );
});

/** Bars.beats ruler over the note area; only the marks in the visible range are rendered. */
function PianoRollRuler({
  signature,
  range,
  pixelsPerBeat,
  scrollLeft,
  viewWidth,
}: {
  signature: TimeSignature;
  range: BeatRange;
  pixelsPerBeat: number;
  scrollLeft: number;
  viewWidth: number;
}) {
  const originPx = range.start * pixelsPerBeat;
  const marks = rulerMarks(
    signature,
    pixelsPerBeat,
    originPx + scrollLeft,
    originPx + scrollLeft + viewWidth,
  );
  return (
    <div className="pianoroll-ruler" role="img" aria-label="Clip ruler" data-testid="pianoroll-ruler">
      {marks.map((mark) => {
        const left = `${String((mark.beat - range.start) * pixelsPerBeat)}px`;
        return mark.tick === 1 ? (
          <span
            key={`b${String(mark.bar)}`}
            className="pianoroll-ruler-bar"
            style={{ left }}
            data-testid={`pianoroll-ruler-bar-${String(mark.bar)}`}
            data-bar={mark.bar}
            data-beat={mark.beat}
          >
            {mark.label}
          </span>
        ) : (
          <span
            key={`t${String(mark.bar)}.${String(mark.tick)}`}
            className={
              mark.label === ""
                ? "pianoroll-ruler-tick"
                : "pianoroll-ruler-tick pianoroll-ruler-tick-labelled"
            }
            style={{ left }}
            data-bar={mark.bar}
            data-tick={mark.tick}
            data-beat={mark.beat}
          >
            {mark.label}
          </span>
        );
      })}
    </div>
  );
}

/** Clip name, note count, zoom buttons (children) and the close button above the piano roll. */
function PianoRollToolbar({
  clip,
  noteCount,
  onClose,
  children,
}: {
  clip: Clip | null;
  noteCount: number | null;
  onClose: () => void;
  children?: ReactNode;
}) {
  return (
    <div className="pianoroll-toolbar">
      <span className="pianoroll-clip-swatch" style={{ background: clip?.color }} aria-hidden="true" />
      <span className="pianoroll-clip-name" data-testid="pianoroll-clip-name">
        {clip?.name ?? "Clip not found"}
      </span>
      {noteCount === null ? null : (
        <span className="pianoroll-clip-info">
          {noteCount === 1 ? "1 note" : `${String(noteCount)} notes`}
        </span>
      )}
      <span className="pianoroll-toolbar-spacer" />
      {children}
      <button
        type="button"
        className="pianoroll-close"
        aria-label="Close clip"
        title="Close clip"
        onClick={onClose}
      >
        ×
      </button>
    </div>
  );
}

function PianoRollEditor({
  clip,
  notes,
  signature,
  error,
  onRetry,
  onClose,
}: {
  clip: Clip;
  /** The clip's notes, or null while they are loading. */
  notes: readonly Note[] | null;
  signature: TimeSignature;
  /** Why loading the notes failed, or null. */
  error: string | null;
  onRetry: () => void;
  onClose: () => void;
}) {
  const scrollRef = useRef<HTMLDivElement>(null);
  const size = useElementSize(scrollRef);
  const viewWidth = Math.max(0, size.width - KEYS_WIDTH);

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
  const initialized = useRef(false);

  const applyView = useCallback((next: View, scroll: ScrollOffset) => {
    viewRef.current = next;
    pendingScroll.current = scroll;
    setView(next);
    setScrollLeft(scroll.left);
    setViewSequence((sequence) => sequence + 1);
  }, []);

  const noteList = notes ?? [];
  const range = clipBeatRange(clip, noteList, signature);

  // On opening (once the notes are known): fit the clip's bars to the width and scroll to its notes.
  useLayoutEffect(() => {
    const element = scrollRef.current;
    if (initialized.current || notes === null || element === null) return;
    const width = element.clientWidth - KEYS_WIDTH;
    const height = element.clientHeight - RULER_HEIGHT;
    if (width <= 0 || height <= 0) return;
    initialized.current = true;
    const openRange = clipBeatRange(clip, notes, signature);
    const pixelsPerBeat = fitPixelsPerBeat(openRange, width);
    const rowHeight = viewRef.current.rowHeight;
    applyView(
      { pixelsPerBeat, rowHeight, opened: true },
      {
        left: initialScrollLeft(clip, notes, openRange, pixelsPerBeat, width),
        top: initialScrollTop(pitchSpan(notes), rowHeight, height),
      },
    );
  }, [clip, notes, signature, applyView, size]);

  // Apply the pending scroll offset after the content got its new size.
  useLayoutEffect(() => {
    const element = scrollRef.current;
    const pending = pendingScroll.current;
    if (element === null || pending === null) return;
    pendingScroll.current = null;
    element.scrollLeft = pending.left;
    element.scrollTop = pending.top;
  }, [viewSequence]);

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
    [applyView],
  );

  /** Anchor in view px for a pointer position, or the view centre without one. */
  const anchorAt = useCallback((clientX: number | null, clientY: number | null): [number, number] => {
    const element = scrollRef.current;
    if (element === null) return [0, 0];
    const box = element.getBoundingClientRect();
    const width = Math.max(0, element.clientWidth - KEYS_WIDTH);
    const height = Math.max(0, element.clientHeight - RULER_HEIGHT);
    const x = clientX === null ? width / 2 : clientX - box.left - element.clientLeft - KEYS_WIDTH;
    const y = clientY === null ? height / 2 : clientY - box.top - element.clientTop - RULER_HEIGHT;
    return [Math.min(Math.max(x, 0), width), Math.min(Math.max(y, 0), height)];
  }, []);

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
  }, [zoomHorizontally, zoomVertically]);

  const { pixelsPerBeat, rowHeight } = view;
  const bar = beatsPerBar(signature);
  const visibleBars = Math.ceil(viewWidth / pixelsPerBeat / bar);
  const shownEnd = Math.max(range.end, range.start + visibleBars * bar);
  const timelineWidth = (shownEnd - range.start) * pixelsPerBeat;
  const grid = gridSpacing(signature, pixelsPerBeat);
  const sixteenthPx = (beatsPerTick(signature) / 4) * pixelsPerBeat;
  const finePx = sixteenthPx >= MIN_FINE_LINE_PX ? sixteenthPx : grid.minorPx;
  const clipStartX = (clip.start - range.start) * pixelsPerBeat;
  const clipEndX = clipStartX + clip.length * pixelsPerBeat;

  const rootStyle = {
    "--pr-keys-width": `${String(KEYS_WIDTH)}px`,
    "--pr-ruler-height": `${String(RULER_HEIGHT)}px`,
    "--pr-row-height": `${String(rowHeight)}px`,
    "--pr-timeline-width": `${String(timelineWidth)}px`,
    "--pr-grid-major": `${String(grid.majorPx)}px`,
    "--pr-grid-major-offset": `${String(-((range.start * pixelsPerBeat) % grid.majorPx))}px`,
    "--pr-grid-minor": `${String(grid.minorPx)}px`,
    "--pr-grid-fine": `${String(finePx)}px`,
    // Clip colour is project data from the engine, not a theme value.
    "--clip-color": clip.color,
  } as CSSProperties;

  return (
    <>
      <PianoRollToolbar clip={clip} noteCount={notes?.length ?? null} onClose={onClose}>
        <div className="pianoroll-zoom" role="group" aria-label="Piano roll zoom">
          <button
            type="button"
            aria-label="Zoom out horizontally"
            title="Zoom out horizontally (Ctrl+wheel)"
            onClick={() => zoomHorizontally(0.5, null, null)}
          >
            H−
          </button>
          <button
            type="button"
            aria-label="Zoom in horizontally"
            title="Zoom in horizontally (Ctrl+wheel)"
            onClick={() => zoomHorizontally(2, null, null)}
          >
            H+
          </button>
          <button
            type="button"
            aria-label="Zoom out vertically"
            title="Zoom out vertically (Alt+wheel)"
            onClick={() => zoomVertically(-1, null, null)}
          >
            V−
          </button>
          <button
            type="button"
            aria-label="Zoom in vertically"
            title="Zoom in vertically (Alt+wheel)"
            onClick={() => zoomVertically(1, null, null)}
          >
            V+
          </button>
        </div>
      </PianoRollToolbar>
      {error === null ? null : (
        <p className="pianoroll-error" role="alert" data-testid="pianoroll-error">
          <span>Could not load the clip&apos;s notes: {error}</span>
          <button type="button" onClick={onRetry}>
            Retry
          </button>
        </p>
      )}
      <div
        className="pianoroll-scroll"
        ref={scrollRef}
        style={rootStyle}
        data-testid="pianoroll-scroll"
        data-pixels-per-beat={pixelsPerBeat}
        data-row-height={rowHeight}
        data-range-start={range.start}
        data-opened={view.opened}
        onScroll={(event) => {
          if (pendingScroll.current !== null) return; // a zoom offset is about to be applied
          setScrollLeft(event.currentTarget.scrollLeft);
        }}
      >
        <div className="pianoroll-content">
          <div className="pianoroll-ruler-row">
            <div className="pianoroll-corner" />
            <PianoRollRuler
              signature={signature}
              range={range}
              pixelsPerBeat={pixelsPerBeat}
              scrollLeft={scrollLeft}
              viewWidth={viewWidth}
            />
          </div>
          <div className="pianoroll-body">
            <Keyboard rowHeight={rowHeight} />
            <div className="pianoroll-grid" data-testid="pianoroll-grid">
              <Rows />
              <div className="pianoroll-gridlines" aria-hidden="true" />
              <div className="pianoroll-outside" style={{ left: 0, width: `${String(clipStartX)}px` }} />
              <div className="pianoroll-outside" style={{ left: `${String(clipEndX)}px`, right: 0 }} />
              <Notes
                notes={noteList}
                offsetBeats={clip.start - range.start}
                pixelsPerBeat={pixelsPerBeat}
                rowHeight={rowHeight}
              />
            </div>
          </div>
        </div>
      </div>
    </>
  );
}

/** The detail panel's clip view: the piano roll of the MIDI clip `clipId`, or a hint if it is gone. */
export function PianoRoll({
  client,
  status,
  project,
  clipId,
  onClose,
}: {
  client: EngineClient;
  status: ConnectionStatus;
  project: Project | null;
  clipId: string;
  onClose: () => void;
}) {
  const clip = findClip(project, clipId);
  const { notes, error, retry } = useOpenClipNotes(client, status, clip);
  const signature = project?.timeSignature ?? DEFAULT_SIGNATURE;
  return (
    <section
      className="pianoroll"
      aria-label={clip === null ? "Piano roll" : `Piano roll: ${clip.name}`}
      data-testid="pianoroll"
      data-clip-id={clipId}
      data-loaded={notes !== null}
    >
      {clip === null || clip.kind !== "midi" ? (
        <>
          <PianoRollToolbar clip={null} noteCount={null} onClose={onClose} />
          <p className="panel-hint">The clip no longer exists.</p>
        </>
      ) : (
        <PianoRollEditor
          key={clip.id}
          clip={clip}
          notes={notes}
          signature={signature}
          error={error}
          onRetry={retry}
          onClose={onClose}
        />
      )}
    </section>
  );
}
