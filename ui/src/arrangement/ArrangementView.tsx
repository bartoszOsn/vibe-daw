// Read-only arrangement view (T-027): bars.beats ruler, one lane per track with its clips, horizontal
// zoom and scroll, vertical scroll. Everything shown comes from the engine (project.get / project.changed
// and notes.list); zoom and scroll positions are view-only state and never reach the engine.
//
// T-032 adds the transport overlays: the loop strip above the ruler (loop brace), click on the ruler to
// move the playhead, and the playhead line. They send transport.* commands; the playhead reads the
// transport store, so playback does not re-render the arrangement.
//
// T-028 adds clip editing (useClipEditing): clips and lanes get their handlers through
// ClipEditingContext, and dragged clips are previewed by ClipGhosts.
//
// T-078 adds automation mode (A or the "Automation" button in the ruler corner): an automation lane under
// each track (AutomationRow, data and commands from useAutomation through AutomationContext).
//
// T-075 adds recording: the track headers' arm/input/monitor controls (useTrackRecording through
// TrackRecordingContext) and the growing clips of a take in progress (recordingProgress, RecordingClip).
//
// Rendering: plain DOM in one native scroll container. The ruler row sticks to the top and the track
// headers stick to the right, so lanes, clips and ruler share one coordinate system (x = beat * zoom from
// the content's left edge) and stay aligned with the track rows. Lanes and clips are memoised, so a scroll
// only re-renders the ruler, which renders just the visible marks, and now and then the looped clips, which draw
// just the repeats in view (DrawnRangeContext, T-219). Bar/tick grid lines are CSS gradients;
// a clip's note preview is a single SVG path, an audio clip's waveform one SVG path per channel (T-033,
// peaks from clip.getPeaks at a resolution chosen from the zoom, see useClipPeaks).
import type { Project } from "@vibe-daw/schema";
import {
  type CSSProperties,
  type ReactNode,
  useCallback,
  useEffect,
  useLayoutEffect,
  useMemo,
  useRef,
  useState,
} from "react";
import { TrackList } from "../components/TrackList";
import type { ConnectionStatus, EngineClient } from "../engine/rpcClient";
import { isEditableTarget } from "../keyboard/isEditableTarget";
import { useElementSize } from "../layout/useElementSize";
import { useRecordingStore } from "../recording/recordingStore";
import { TrackRecordingContext, useTrackRecording } from "../recording/useTrackRecording";
import type { TransportStore } from "../transport/transportStore";
import { ClipGhosts } from "./ClipGhosts";
import { DrawnRangeContext, drawnPixels } from "./clipRepeats";
import { LoopStrip } from "./LoopStrip";
import { Playhead } from "./Playhead";
import { Ruler } from "./Ruler";
import {
  anchoredScrollLeft,
  clampZoom,
  editSnapStepBeats,
  gridSpacing,
  snapBeat,
  snapStepBeats,
  timelineBeats,
  zoomLimits,
} from "./timeline";
import { AutomationContext, useAutomation } from "./useAutomation";
import { ClipEditingContext, useClipEditing } from "./useClipEditing";
import { useClipNotes } from "./useClipNotes";
import { useClipPeaks } from "./useClipPeaks";
import type { TrackEditing } from "./useTrackEditing";

const DEFAULT_SIGNATURE = { numerator: 4, denominator: 4 } as const;
const DEFAULT_TEMPO = 120;
/** Wheel delta (px) that zooms by a factor of two: one notch of a standard mouse wheel. */
const WHEEL_PX_PER_ZOOM_STEP = 100;
/** Wheel deltas in lines or pages (Firefox, some mice) converted to px. */
const WHEEL_LINE_PX = WHEEL_PX_PER_ZOOM_STEP / 3;
const WHEEL_PAGE_PX = 800;
/** Track list while no project is loaded; one constant so the TrackList memo holds. */
const NO_TRACKS: Project["tracks"] = [];

function songEndBeats(project: Project | null): number {
  let end = 0;
  for (const track of project?.tracks ?? []) {
    for (const clip of track.clips) end = Math.max(end, clip.start + clip.length);
  }
  return end;
}

export function ArrangementView({
  client,
  status,
  project,
  trackEditing,
  transport,
  onError,
  children,
}: {
  client: EngineClient;
  status: ConnectionStatus;
  project: Project | null;
  /** Selection, rename and track commands for the track headers (T-029). */
  trackEditing: TrackEditing;
  /** Transport state store and its immediate refresh (after a transport command). */
  transport: { store: TransportStore; refresh: () => void };
  /** Shows a failed command. */
  onError: (message: string) => void;
  /** Content of the header column under the last track (the add-track buttons). */
  children: ReactNode;
}) {
  const notes = useClipNotes(client, status, project);
  const signature = project?.timeSignature ?? DEFAULT_SIGNATURE;
  const tempoBpm = project?.tempoBpm ?? DEFAULT_TEMPO;

  const scrollRef = useRef<HTMLElement>(null);
  const container = useElementSize(scrollRef);
  // Width of the track header column (a fixed size token), read once from CSS.
  const [headerWidth, setHeaderWidth] = useState(0);
  useLayoutEffect(() => {
    const element = scrollRef.current;
    if (element === null) return;
    setHeaderWidth(parseFloat(getComputedStyle(element).getPropertyValue("--size-track-header")) || 0);
  }, []);
  const viewWidth = Math.max(0, container.width - headerWidth);

  const [pixelsPerBeat, setPixelsPerBeat] = useState<number>(zoomLimits.initial);
  const peaks = useClipPeaks(client, status, project, pixelsPerBeat);
  const [scrollLeft, setScrollLeft] = useState(0);
  // Latest zoom and scroll offset, also between a zoom and the next render (several wheel events can
  // arrive before React renders), and the scroll offset still to be applied after the next render.
  const zoomRef = useRef<number>(zoomLimits.initial);
  const scrollLeftRef = useRef(0);
  const pendingScrollLeft = useRef<number | null>(null);
  // Incremented by every effective zoom step. It keys the layout effect that applies pendingScrollLeft, so
  // the effect runs (and clears it) even when several steps cancel out before React renders and leave
  // pixelsPerBeat and scrollLeft unchanged.
  const [zoomSequence, setZoomSequence] = useState(0);
  // Last pointer x (client px) over the arrangement; the zoom anchor for the +/- keys.
  const pointerClientX = useRef<number | null>(null);

  /** Zooms by `factor`, keeping the beat under `anchorClientX` (or the left edge) in place. */
  const zoomBy = useCallback(
    (factor: number, anchorClientX: number | null) => {
      const element = scrollRef.current;
      if (element === null) return;
      const previous = zoomRef.current;
      const next = clampZoom(previous * factor);
      if (next === previous) return;
      const left = element.getBoundingClientRect().left + element.clientLeft;
      const anchorX = anchorClientX === null ? 0 : Math.min(Math.max(anchorClientX - left, 0), viewWidth);
      const nextScrollLeft = anchoredScrollLeft(anchorX, scrollLeftRef.current, previous, next);
      zoomRef.current = next;
      scrollLeftRef.current = nextScrollLeft;
      pendingScrollLeft.current = nextScrollLeft;
      setPixelsPerBeat(next);
      setScrollLeft(nextScrollLeft); // widens the timeline if needed before the offset is applied
      setZoomSequence((sequence) => sequence + 1);
    },
    [viewWidth],
  );

  // Apply the anchored scroll offset once the content has its new width.
  useLayoutEffect(() => {
    const element = scrollRef.current;
    const pending = pendingScrollLeft.current;
    if (element === null || pending === null) return;
    pendingScrollLeft.current = null;
    element.scrollLeft = pending;
  }, [zoomSequence]);

  // Ctrl+wheel zooms. Registered natively because React's wheel listener is passive and the browser's
  // own page zoom must be prevented.
  useEffect(() => {
    const element = scrollRef.current;
    if (element === null) return;
    const onWheel = (event: WheelEvent): void => {
      if (!event.ctrlKey || event.deltaY === 0) return;
      event.preventDefault();
      const unit =
        event.deltaMode === WheelEvent.DOM_DELTA_LINE
          ? WHEEL_LINE_PX
          : event.deltaMode === WheelEvent.DOM_DELTA_PAGE
            ? WHEEL_PAGE_PX
            : 1;
      const steps = Math.max(-2, Math.min(2, (-event.deltaY * unit) / WHEEL_PX_PER_ZOOM_STEP));
      zoomBy(2 ** steps, event.clientX);
    };
    element.addEventListener("wheel", onWheel, { passive: false });
    return () => element.removeEventListener("wheel", onWheel);
  }, [zoomBy]);

  // + and - zoom in and out (no modifiers, not while typing), anchored under the mouse if it is over the
  // arrangement, else at the left edge of the visible timeline.
  useEffect(() => {
    const onKeyDown = (event: KeyboardEvent): void => {
      if (event.defaultPrevented || event.ctrlKey || event.metaKey || event.altKey) return;
      if (isEditableTarget(event.target)) return;
      const zoomIn = event.key === "+" || event.key === "=" || event.code === "NumpadAdd";
      const zoomOut = event.key === "-" || event.key === "_" || event.code === "NumpadSubtract";
      if (!zoomIn && !zoomOut) return;
      event.preventDefault();
      zoomBy(zoomIn ? 2 : 0.5, pointerClientX.current);
    };
    window.addEventListener("keydown", onKeyDown);
    return () => window.removeEventListener("keydown", onKeyDown);
  }, [zoomBy]);

  const { store: transportStore, refresh: refreshTransport } = transport;
  const snapStep = snapStepBeats(signature, pixelsPerBeat);
  const canEdit = status === "open" && project !== null;
  const editSnapStep = editSnapStepBeats(signature, pixelsPerBeat);
  const contentRef = useRef<HTMLDivElement>(null);
  const clipEditing = useClipEditing({
    client,
    project,
    canEdit,
    pixelsPerBeat,
    snapStep: editSnapStep,
    contentRef,
    onSelectTrack: trackEditing.actions.select,
    onError,
  });

  const recordingProgress = useRecordingStore(client, status, transportStore);
  const trackRecording = useTrackRecording({
    client,
    status,
    canEdit,
    progress: recordingProgress,
    onError,
  });

  const setPosition = useCallback(
    (beat: number): void => {
      client.call("transport.setPosition", { position: snapBeat(beat, snapStep) }).then(
        (state) => {
          transportStore.set(state);
          refreshTransport();
        },
        (reason: unknown) =>
          onError(
            `Could not move the playhead: ${reason instanceof Error ? reason.message : String(reason)}`,
          ),
      );
    },
    [client, snapStep, transportStore, refreshTransport, onError],
  );

  const setLoop = useCallback(
    (range: { start: number; length: number }): Promise<boolean> =>
      client.call("transport.setLoop", range).then(
        (state) => {
          transportStore.set(state);
          return true;
        },
        (reason: unknown) => {
          onError(`Could not set the loop: ${reason instanceof Error ? reason.message : String(reason)}`);
          return false;
        },
      ),
    [client, transportStore, onError],
  );

  const beats = timelineBeats(songEndBeats(project), signature, pixelsPerBeat, scrollLeft, viewWidth);
  const timelineWidth = Math.max(beats * pixelsPerBeat, viewWidth);
  const automation = useAutomation({
    client,
    status,
    project,
    canEdit,
    pixelsPerBeat,
    timelineWidth,
    snapStep: editSnapStep,
    onError,
  });
  const toggleAutomation = automation.toggle;

  // A toggles automation mode (lanes under the tracks), as in Ableton Live; not while typing, not with
  // modifiers and not from inside the piano roll.
  useEffect(() => {
    const onKeyDown = (event: KeyboardEvent): void => {
      if (event.defaultPrevented || event.repeat || event.ctrlKey || event.metaKey || event.altKey) return;
      if (event.key !== "a" && event.key !== "A") return;
      if (isEditableTarget(event.target)) return;
      if (event.target instanceof Element && event.target.closest(".pianoroll, [role=dialog]") !== null)
        return;
      event.preventDefault();
      toggleAutomation();
    };
    window.addEventListener("keydown", onKeyDown);
    return () => window.removeEventListener("keydown", onKeyDown);
  }, [toggleAutomation]);
  const { fromPx, toPx } = drawnPixels(scrollLeft, viewWidth);
  const drawnRange = useMemo(
    () => ({ from: fromPx / pixelsPerBeat, to: toPx / pixelsPerBeat }),
    [fromPx, toPx, pixelsPerBeat],
  );
  const grid = gridSpacing(signature, pixelsPerBeat);
  const contentStyle = {
    "--timeline-width": `${String(timelineWidth)}px`,
    "--grid-major": `${String(grid.majorPx)}px`,
    "--grid-minor": `${String(grid.minorPx)}px`,
    "--grid-fine": `${String(editSnapStep * pixelsPerBeat)}px`,
  } as CSSProperties;

  return (
    <main
      className="arrangement"
      aria-label="Arrangement"
      data-testid="arrangement-view"
      data-pixels-per-beat={pixelsPerBeat}
      data-snap-step={editSnapStep}
      ref={scrollRef}
      onScroll={(event) => {
        const left = event.currentTarget.scrollLeft;
        if (pendingScrollLeft.current !== null) return; // a zoom offset is about to be applied
        scrollLeftRef.current = left;
        setScrollLeft(left);
      }}
      onPointerMove={(event) => {
        pointerClientX.current = event.clientX;
      }}
      onPointerLeave={() => {
        pointerClientX.current = null;
      }}
    >
      <div className="arrangement-content" style={contentStyle} ref={contentRef}>
        <div className="ruler-row">
          <LoopStrip
            loop={project?.loop ?? null}
            pixelsPerBeat={pixelsPerBeat}
            snapStep={snapStep}
            disabled={!canEdit}
            onSetLoop={setLoop}
          />
          <Ruler
            signature={signature}
            tempoBpm={tempoBpm}
            pixelsPerBeat={pixelsPerBeat}
            scrollLeft={scrollLeft}
            viewWidth={viewWidth}
            onPressBeat={canEdit ? setPosition : undefined}
          >
            <Playhead
              store={transportStore}
              pixelsPerBeat={pixelsPerBeat}
              className="ruler-playhead"
              testId="ruler-playhead"
            />
          </Ruler>
          <div className="ruler-corner">
            <span className="ruler-corner-name">
              {project === null ? "No project" : (project.name ?? "Untitled")}
            </span>
            <button
              type="button"
              className="automation-toggle"
              aria-pressed={automation.shown}
              aria-keyshortcuts="A"
              title="Show automation lanes (A)"
              onClick={toggleAutomation}
            >
              Automation
            </button>
          </div>
        </div>

        <Playhead
          store={transportStore}
          pixelsPerBeat={pixelsPerBeat}
          className="playhead"
          testId="playhead"
        />

        <ClipEditingContext.Provider value={clipEditing.value}>
          <TrackRecordingContext.Provider value={trackRecording}>
            <AutomationContext.Provider value={automation.shown ? automation.value : null}>
              <DrawnRangeContext.Provider value={drawnRange}>
                <TrackList
                  tracks={project?.tracks ?? NO_TRACKS}
                  notes={notes}
                  peaks={peaks}
                  pixelsPerBeat={pixelsPerBeat}
                  selectedTrackId={trackEditing.selectedTrackId}
                  renamingTrackId={trackEditing.renamingTrackId}
                  focusRequest={trackEditing.focusRequest}
                  actions={trackEditing.actions}
                  automationShown={automation.shown}
                />
              </DrawnRangeContext.Provider>
            </AutomationContext.Provider>
          </TrackRecordingContext.Provider>
        </ClipEditingContext.Provider>
        <ClipGhosts ghosts={clipEditing.ghosts} />

        <div className="drop-row">
          {/* The text is in the timeline part of this row, so the header column has no gap above it (T-202). */}
          <div className="lane-filler">
            {project?.tracks.length === 0 ? <p className="tracks-empty">No tracks yet</p> : null}
          </div>
          {children}
        </div>
      </div>
    </main>
  );
}
