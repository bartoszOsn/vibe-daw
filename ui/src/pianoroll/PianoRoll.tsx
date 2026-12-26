// Piano roll (T-030): the notes of one MIDI clip in the detail panel. Piano keyboard with note names on the
// left, bars.beats ruler on top, one row per MIDI pitch (127 at the top), notes shaded by velocity.
//
// Coordinates: x = (song beat - range.start) * pixelsPerBeat from the left edge of the note area, where
// range.start is the bar line at or before the clip start (in a looped clip: before the loop, see noteRange.ts);
// y = (127 - pitch) * rowHeight. The ruler shows song bars.beats, as in the arrangement. Everything shown comes from
// the engine (project snapshot and notes.list), plus the local preview of an edit being dragged.
//
// This file only puts the parts together (T-170):
//   usePianoRollView   zoom and scroll            noteGrid            grid lines and the snap step
//   useNoteEditing     selection and gestures     tools/              one module per mouse tool
//   usePendingNotes    edits still in flight      noteShortcuts       keys of the note editor
//   useNoteClipboard   copy, cut, paste           PasteMarker         where Ctrl+V pastes
//   usePianoKeys       lit and pressed key        notePreview         playing notes
//   noteRange          the clip or its loop: the range that all of the above use
//   LoopInfo, LoopBrace, LoopPlayhead: what only a looped clip shows (T-220)
//   Keyboard, Rows, Notes, PianoRollRuler, VelocityLane, PianoRollToolbar: what is drawn
import type { Clip, Note, Project, TimeSignature } from "@vibe-daw/schema";
import { type CSSProperties, useEffect, useMemo, useRef, useState } from "react";
import { beatsPerBar } from "../arrangement/timeline";
import type { ConnectionStatus, EngineClient } from "../engine/rpcClient";
import type { TransportStore } from "../transport/transportStore";
import { useElementSize } from "../layout/useElementSize";
import { Keyboard } from "./Keyboard";
import { forgetNoteLength } from "./lastNoteLength";
import { LoopBrace } from "./LoopBrace";
import { LoopInfo } from "./LoopInfo";
import { LoopPlayhead } from "./LoopPlayhead";
import { noteGrid } from "./noteGrid";
import { contentOrigin, isInRange, notesRange } from "./noteRange";
import { DraftNotes, Notes, SelectionRect } from "./Notes";
import { KEYS_WIDTH, RULER_HEIGHT } from "./pianoRollLayout";
import { clipBeatRange } from "./pianoRollMath";
import { usePianoRollSettings } from "./pianoRollSettings";
import { PianoRollRuler } from "./PianoRollRuler";
import { PasteMarker } from "./PasteMarker";
import { GridList, NoteTools, PianoRollToolbar, ZoomButtons } from "./PianoRollToolbar";
import { PreviewSwitch } from "./PreviewSwitch";
import { Rows } from "./Rows";
import { useNoteEditing } from "./useNoteEditing";
import { useNotePreview } from "./useNotePreview";
import { useOpenClipNotes } from "./useOpenClipNotes";
import { usePianoKeys } from "./usePianoKeys";
import { usePianoRollView } from "./usePianoRollView";
import { VelocityLane } from "./VelocityLane";
import "./pianoRoll.css";

/** Height of the velocity lane under the note area (border-box; the bars use its measured inner height). */
const VELOCITY_LANE_HEIGHT = 48;

const DEFAULT_SIGNATURE = { numerator: 4, denominator: 4 } as const;

/** The clip and the id of its track. */
function findClip(project: Project | null, clipId: string): { clip: Clip; trackId: string } | null {
  for (const track of project?.tracks ?? []) {
    for (const clip of track.clips) if (clip.id === clipId) return { clip, trackId: track.id };
  }
  return null;
}

function PianoRollEditor({
  client,
  trackId,
  clip,
  notes,
  notesRequestedAt,
  signature,
  error,
  onRetry,
  onClose,
  onError,
  takeFocusRequest,
  transport,
}: {
  client: EngineClient;
  trackId: string;
  clip: Clip;
  /** The clip's notes, or null while they are loading. */
  notes: readonly Note[] | null;
  /** Edit sequence number taken when the request for `notes` was sent (useOpenClipNotes). */
  notesRequestedAt: number;
  signature: TimeSignature;
  /** Why loading the notes failed, or null. */
  error: string | null;
  onRetry: () => void;
  onClose: () => void;
  onError: (message: string) => void;
  /** True once per keyboard open of a clip: the note editor then takes the focus. */
  takeFocusRequest: () => boolean;
  transport: TransportStore;
}) {
  const scrollRef = useRef<HTMLDivElement>(null);
  const size = useElementSize(scrollRef);
  const viewWidth = Math.max(0, size.width - KEYS_WIDTH);

  // A looped clip shows only its loop; the notes outside it are shown on request.
  const isLooped = clip.loop !== undefined;
  const [showOutside, setShowOutside] = useState({ on: false, fitRequest: 0 });
  const heard = useMemo(() => notesRange(clip), [clip]);
  const heardNotes = useMemo(
    () => (isLooped && notes !== null ? notes.filter((note) => isInRange(note, heard)) : notes),
    [isLooped, notes, heard],
  );
  const range = clipBeatRange(clip, notes ?? [], signature, showOutside.on);

  // Opening a clip with the keyboard moves the focus into the note editor.
  // Each request is handled once (the owner remembers it), so a later mount does not steal the focus.
  useEffect(() => {
    if (takeFocusRequest()) scrollRef.current?.focus({ preventScroll: true });
  }, [takeFocusRequest]);

  const view = usePianoRollView({
    scrollRef,
    size,
    clip,
    notes: showOutside.on ? notes : heardNotes,
    range,
    fitRequest: showOutside.fitRequest,
  });
  const { pixelsPerBeat, rowHeight, scrollLeft } = view;
  const [settings, updateSettings] = usePianoRollSettings();
  const preview = useNotePreview(client, trackId, settings.notePreview);
  const keys = usePianoKeys({ scrollRef, rowHeight, preview });
  const bar = beatsPerBar(signature);
  const visibleBars = Math.ceil(viewWidth / pixelsPerBeat / bar);
  const shownEnd = Math.max(range.end, range.start + visibleBars * bar);
  const timelineWidth = (shownEnd - range.start) * pixelsPerBeat;
  const grid = noteGrid(signature, pixelsPerBeat, settings.grid);
  const origin = contentOrigin(clip);
  // Notes outside the shown time cannot be seen or scrolled to, so they cannot be selected or changed either.
  const shownNotes = useMemo(
    () =>
      isLooped && notes !== null
        ? notes.filter((note) => isInRange(note, { start: range.start - origin, end: shownEnd - origin }))
        : notes,
    [isLooped, notes, range.start, shownEnd, origin],
  );
  const editing = useNoteEditing({
    client,
    clip,
    notes: shownNotes,
    notesRequestedAt,
    snapStep: grid.snapStep,
    pixelsPerBeat,
    rowHeight,
    rangeStart: range.start,
    onError,
    editorRef: scrollRef,
    preview,
    transport,
  });
  const offsetBeats = origin - range.start;
  const startX = (offsetBeats + heard.start) * pixelsPerBeat;
  const endX = (offsetBeats + heard.end) * pixelsPerBeat;
  const loop = isLooped ? heard : null;

  const rootStyle = {
    "--pr-keys-width": `${String(KEYS_WIDTH)}px`,
    "--pr-ruler-height": `${String(RULER_HEIGHT)}px`,
    "--pr-row-height": `${String(rowHeight)}px`,
    "--pr-timeline-width": `${String(timelineWidth)}px`,
    "--pr-grid-major": `${String(grid.majorPx)}px`,
    "--pr-grid-major-offset": `${String(-((range.start * pixelsPerBeat) % grid.majorPx))}px`,
    "--pr-grid-minor": `${String(grid.minorPx)}px`,
    "--pr-grid-fine": `${String(grid.finePx)}px`,
    // The lines count from the song start, not from the bar line at the left edge.
    "--pr-grid-minor-offset": `${String(-((range.start * pixelsPerBeat) % grid.minorPx))}px`,
    "--pr-grid-fine-offset": `${String(-((range.start * pixelsPerBeat) % grid.finePx))}px`,
    // Clip colour is project data from the engine, not a theme value.
    "--clip-color": clip.color,
  } as CSSProperties;

  return (
    <>
      <PianoRollToolbar
        clip={clip}
        noteCount={heardNotes?.length ?? null}
        loopInfo={
          <LoopInfo
            clip={clip}
            outsideCount={(notes?.length ?? 0) - (heardNotes?.length ?? 0)}
            showsOutside={showOutside.on}
            onShowOutside={(on) => setShowOutside(({ fitRequest }) => ({ on, fitRequest: fitRequest + 1 }))}
          />
        }
        notice={editing.notice}
        onClose={onClose}
      >
        <GridList
          choice={settings.grid}
          onChoose={(choice) => {
            forgetNoteLength();
            updateSettings({ grid: choice });
          }}
          onMouseChoice={() => scrollRef.current?.focus({ preventScroll: true })}
        />
        <PreviewSwitch
          on={settings.notePreview}
          onChange={(notePreview) => updateSettings({ notePreview })}
        />
        <NoteTools
          mode={editing.mode}
          setMode={editing.setMode}
          hasNotes={shownNotes !== null && shownNotes.length > 0}
          onQuantize={editing.quantize}
        />
        <ZoomButtons
          onZoomHorizontally={(factor) => view.zoomHorizontally(factor, null, null)}
          onZoomVertically={(direction) => view.zoomVertically(direction, null, null)}
        />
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
        data-snap-step={grid.snapStep}
        data-mode={editing.mode}
        tabIndex={0}
        role="group"
        aria-label="Note editor"
        aria-roledescription="piano roll"
        aria-keyshortcuts="Delete Control+A Control+C Control+X Control+V Control+D Control+U ArrowLeft ArrowRight ArrowUp ArrowDown Shift+ArrowUp Shift+ArrowDown Escape B"
        onKeyDown={editing.onKeyDown}
        onScroll={(event) => {
          view.onScroll(event);
          keys.onScroll();
        }}
        onPointerMove={keys.onPointerMove}
        onPointerLeave={keys.onPointerLeave}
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
            >
              {loop === null ? null : (
                <LoopBrace clip={clip} range={loop} offsetBeats={offsetBeats} pixelsPerBeat={pixelsPerBeat} />
              )}
            </PianoRollRuler>
          </div>
          <div className="pianoroll-body">
            <Keyboard
              rowHeight={rowHeight}
              store={keys.store}
              onPointerDown={keys.onKeyPointerDown}
              onPointerLost={keys.onKeyPointerLost}
            />
            <div
              className="pianoroll-grid"
              data-testid="pianoroll-grid"
              data-mode={editing.mode}
              onPointerDown={editing.onGridPointerDown}
              onContextMenu={editing.onGridContextMenu}
              onPointerMove={editing.onPointerMove}
              onPointerUp={editing.onPointerUp}
              onPointerCancel={editing.onPointerCancel}
            >
              <Rows />
              <div className="pianoroll-gridlines" aria-hidden="true" />
              <div className="pianoroll-outside" style={{ left: 0, width: `${String(startX)}px` }} />
              <div className="pianoroll-outside" style={{ left: `${String(endX)}px`, right: 0 }} />
              <Notes
                notes={editing.displayNotes}
                selected={editing.selected}
                loop={loop}
                offsetBeats={offsetBeats}
                pixelsPerBeat={pixelsPerBeat}
                rowHeight={rowHeight}
              />
              <DraftNotes
                notes={editing.drafts}
                offsetBeats={offsetBeats}
                pixelsPerBeat={pixelsPerBeat}
                rowHeight={rowHeight}
              />
              {editing.pasteBeat === null ? null : (
                <PasteMarker
                  beat={editing.pasteBeat}
                  offsetBeats={offsetBeats}
                  pixelsPerBeat={pixelsPerBeat}
                />
              )}
              {loop === null ? null : (
                <LoopPlayhead
                  store={transport}
                  clip={clip}
                  offsetBeats={offsetBeats}
                  pixelsPerBeat={pixelsPerBeat}
                />
              )}
              {editing.box === null ? null : <SelectionRect box={editing.box} />}
            </div>
          </div>
        </div>
      </div>
      <VelocityLane
        notes={editing.displayNotes}
        selected={editing.selected}
        loop={loop}
        offsetBeats={offsetBeats}
        pixelsPerBeat={pixelsPerBeat}
        scrollLeft={scrollLeft}
        height={VELOCITY_LANE_HEIGHT}
        keysWidth={KEYS_WIDTH}
        timelineWidth={timelineWidth}
        onPointerDown={editing.onVelocityPointerDown}
        onPointerMove={editing.onPointerMove}
        onPointerUp={editing.onPointerUp}
        onPointerCancel={editing.onPointerCancel}
      />
    </>
  );
}

const noFocusRequest = (): boolean => false;

/** The detail panel's clip view: the piano roll of the MIDI clip `clipId`, or a hint if it is gone. */
export function PianoRoll({
  client,
  status,
  project,
  clipId,
  onClose,
  onError,
  takeFocusRequest = noFocusRequest,
  transport,
}: {
  client: EngineClient;
  status: ConnectionStatus;
  project: Project | null;
  clipId: string;
  onClose: () => void;
  /** Shows a failed edit command. */
  onError: (message: string) => void;
  /** Returns true once per keyboard open of a clip; the note editor then takes the focus. */
  takeFocusRequest?: () => boolean;
  transport: TransportStore;
}) {
  const found = findClip(project, clipId);
  const clip = found?.clip ?? null;
  const { notes, error, requestedAt, retry } = useOpenClipNotes(client, status, clip);
  const signature = project?.timeSignature ?? DEFAULT_SIGNATURE;
  return (
    <section
      className="pianoroll"
      aria-label={clip === null ? "Piano roll" : `Piano roll: ${clip.name}`}
      data-testid="pianoroll"
      data-clip-id={clipId}
      data-loaded={notes !== null}
    >
      {found === null || clip === null || clip.kind !== "midi" ? (
        <>
          <PianoRollToolbar clip={null} noteCount={null} onClose={onClose} />
          <p className="panel-hint">The clip no longer exists.</p>
        </>
      ) : (
        <PianoRollEditor
          key={clip.id}
          client={client}
          trackId={found.trackId}
          clip={clip}
          notes={notes}
          notesRequestedAt={requestedAt}
          signature={signature}
          error={error}
          onRetry={retry}
          onClose={onClose}
          onError={onError}
          takeFocusRequest={takeFocusRequest}
          transport={transport}
        />
      )}
    </section>
  );
}
