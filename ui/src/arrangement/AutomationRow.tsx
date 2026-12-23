// A track's automation lane (T-078), shown under the track row in automation mode (A), Ableton-like: the
// envelope of one target (chosen in the lane header) as a line through its breakpoints, flat before the
// first and after the last point. Gestures, one undo step each:
//  - press on an empty part of the lane: adds a point there (beat snapped to the clip edit grid, Alt: no
//    snap; a point already at that beat takes the new value); keep the button down to place it (it stays
//    between its neighbours and keeps them, reaching a neighbour's beat makes a jump);
//  - drag a point: moves it (relative; it cannot pass its neighbours);
//    both are live gestures (T-102, ADR-087): the points are sent while the pointer moves (rate-limited
//    automation.setPoints calls with `gesture`, so the change is heard at once), each call rewriting the
//    whole beat range the gesture has touched so far; the release ends the gesture (one undo step), a
//    cancelled drag ends it at the lane it started from (no step), a lane unmounted mid-drag ends it with
//    its latest points; undo/redo shortcuts are ignored while the button is down;
//  - double-click a point: deletes it (two presses on the same point within DOUBLE_CLICK_MS, neither of
//    them a drag; a press on a point captures the pointer, so the native dblclick does not target it).
// Presses are ignored while the lane's points are stale (pointsHash changed, new points not fetched yet),
// so a gesture never rewrites points from an outdated base.
// The header's "Re-enable automation" button (automation.setEnabled true) shows while the target's
// automation is switched off; the lane is drawn grey then, as in Ableton.
// Points shown come from the engine (useAutomation); a gesture's result is shown until a snapshot newer
// than the command's answer is rendered and its points are fetched (usePendingValue, ADR-049/064).
import type { AutomationLane, AutomationPoint, AutomationTarget, Gesture, Track } from "@vibe-daw/schema";
import { type PointerEvent as ReactPointerEvent, useContext, useEffect, useRef, useState } from "react";
import { useMixerContext, usePendingValue } from "../mixer/useMixer";
import { LiveGesture } from "../engine/liveGesture";
import { commandForKey } from "../keyboard/projectShortcuts";
import {
  addPoint,
  type AutomationEdit,
  automationPath,
  type AutomationTargetKind,
  type BeatRange,
  deletePoint,
  dragLimits,
  formatAutomationValue,
  gestureRequest,
  insertionIndex,
  insertPoint,
  levelToValue,
  movePoint,
  targetKind,
  valueToLevel,
  widenRange,
} from "./automationModel";
import { snapBeat } from "./timeline";
import { AutomationContext, laneKey, shownTarget } from "./useAutomation";

/** Pointer travel (px) before a press on a point becomes a drag. */
const DRAG_THRESHOLD_PX = 3;
/** Two presses this close in time are a double-click (on an empty part of the lane: also within
 *  DRAG_THRESHOLD_PX). */
const DOUBLE_CLICK_MS = 500;

const NO_POINTS: readonly AutomationPoint[] = [];

interface PointDrag {
  pointerId: number;
  /** Index of the dragged point in `base`, or the insertion index of a new point. */
  index: number;
  isNew: boolean;
  /** The lane when the press started. */
  base: readonly AutomationPoint[];
  pressX: number;
  pressY: number;
  startBeat: number;
  startLevel: number;
  limits: { min: number; max: number };
  moved: boolean;
  edit: AutomationEdit | null;
  beat: number;
  value: number;
  /** The live gesture (T-102) and the beats its calls have rewritten so far. */
  gesture: LiveGesture<AutomationEdit["request"], AutomationLane | null>;
  range: BeatRange;
}

function targetName(target: string, targets: readonly AutomationTarget[] | undefined): string {
  const listed = targets?.find((entry) => entry.target === target)?.name;
  if (listed !== undefined) return listed;
  if (target === "volume") return "Volume";
  if (target === "pan") return "Pan";
  return target;
}

/** Chooser options: the listed targets, or (until the list arrives) volume, pan and the automated targets. */
function chooserTargets(track: Track, targets: readonly AutomationTarget[] | undefined): string[] {
  if (targets !== undefined) return targets.map((entry) => entry.target);
  const ids = ["volume", "pan"];
  for (const entry of track.automation) if (!ids.includes(entry.target)) ids.push(entry.target);
  return ids;
}

function AutomationEnvelope({
  track,
  target,
  kind,
  enabled,
}: {
  track: Track;
  target: string;
  kind: AutomationTargetKind;
  enabled: boolean;
}) {
  const automation = useContext(AutomationContext);
  const clock = useMixerContext()?.snapshots ?? null;
  const areaRef = useRef<HTMLDivElement>(null);
  const drag = useRef<PointDrag | null>(null);
  /** The last click (press and release without a drag) on a point. */
  const lastPointClick = useRef<{ time: number; point: AutomationPoint } | null>(null);
  const lastPress = useRef({ time: Number.NEGATIVE_INFINITY, x: 0, y: 0 });

  const summary = track.automation.find((entry) => entry.target === target);
  const cached = automation?.lanes.get(laneKey(track.id, target));
  const fresh = summary === undefined || cached?.hash === summary.pointsHash;
  const enginePoints = summary === undefined ? NO_POINTS : (cached?.points ?? NO_POINTS);
  // The newest Track whose points are loaded: pending values are ordered against it, so a gesture's
  // result stays visible until the points of the snapshot that carries it have been fetched.
  const [freshTrack, setFreshTrack] = useState(track);
  if (fresh && freshTrack !== track) setFreshTrack(track);
  const shown = usePendingValue<readonly AutomationPoint[]>(enginePoints, fresh ? track : freshTrack, clock);
  const points = shown.value;

  // Unmounted while the button is down (e.g. lanes hidden with A mid-drag): the started gesture ends now with
  // the last points sent (one undo step) instead of being closed by the engine after its idle timeout.
  useEffect(
    () => () => {
      const state = drag.current;
      drag.current = null;
      if (state === null) return;
      const last = state.edit?.points ?? state.base;
      // cancel() sends the given points with phase "end" (nothing if no call was sent yet).
      state.gesture.cancel(gestureRequest(last, state.range));
    },
    [],
  );

  // Undo/redo shortcuts while the button is down do nothing (T-102 re-review R1): the drag's undo step is not
  // finished yet. The engine would split the gesture and undo the drag so far, which the next pointer move would
  // redo at once (an audible flicker and an undo that seems to do nothing). After the release, Ctrl+Z undoes the
  // drag. Captured on the window, so it runs before the app's shortcut handler (useProjectCommands), which skips
  // keys whose default is prevented. Kept next to LiveGesture's global guard (T-107), which starts only with the
  // first gesture call: this one also covers a press that has not sent anything yet, whose base points an undo
  // would make stale.
  useEffect(() => {
    const onKeyDown = (event: KeyboardEvent): void => {
      if (drag.current === null) return;
      const command = commandForKey(event);
      if (command === "undo" || command === "redo") event.preventDefault();
    };
    window.addEventListener("keydown", onKeyDown, true);
    return () => window.removeEventListener("keydown", onKeyDown, true);
  }, []);

  if (automation === null) return null;
  const { pixelsPerBeat, timelineWidth, snapStep, canEdit } = automation;

  const area = (): DOMRect | null => areaRef.current?.getBoundingClientRect() ?? null;
  const levelAt = (box: DOMRect, clientY: number): number =>
    box.height <= 0 ? 0 : 1 - (clientY - box.top) / box.height;

  const send = (edit: AutomationEdit, gesture?: Gesture): void => {
    shown.commit(
      edit.points,
      automation.setPoints(track.id, target, edit.request, gesture).then((lane) => lane?.points ?? null),
    );
  };
  const newGesture = (): PointDrag["gesture"] =>
    new LiveGesture((request: AutomationEdit["request"], gesture: Gesture) =>
      automation.setPoints(track.id, target, request, gesture),
    );

  const onPointerDown = (event: ReactPointerEvent<HTMLDivElement>): void => {
    if (event.button !== 0 || !canEdit || drag.current !== null) return;
    event.stopPropagation();
    // Stale points (an agent changed the lane, the new points are not fetched yet): no gesture base.
    if (!fresh) return;
    const box = area();
    if (box === null) return;
    const pointElement = event.target instanceof Element ? event.target.closest("[data-point-index]") : null;
    // The second press of a double-click on an empty part of the lane does not add again (pointer events
    // carry no click count). A press on a point always starts a drag, so a quick re-grab works; a drag
    // that does not move is a click (finish), two of them on one point delete it.
    const now = performance.now();
    const previous = lastPress.current;
    lastPress.current = { time: now, x: event.clientX, y: event.clientY };
    if (
      !(pointElement instanceof HTMLElement) &&
      now - previous.time < DOUBLE_CLICK_MS &&
      Math.abs(event.clientX - previous.x) <= DRAG_THRESHOLD_PX &&
      Math.abs(event.clientY - previous.y) <= DRAG_THRESHOLD_PX
    )
      return;
    const base = points;
    let state: PointDrag;
    if (pointElement instanceof HTMLElement) {
      const index = Number(pointElement.dataset["pointIndex"]);
      const point = base[index];
      if (point === undefined) return;
      state = {
        pointerId: event.pointerId,
        index,
        isNew: false,
        base,
        pressX: event.clientX,
        pressY: event.clientY,
        startBeat: point.beat,
        startLevel: valueToLevel(kind, point.value),
        limits: dragLimits(base, index, false),
        moved: false,
        edit: null,
        beat: point.beat,
        value: point.value,
        gesture: newGesture(),
        range: { start: point.beat, end: point.beat },
      };
    } else {
      const raw = Math.max(0, (event.clientX - box.left) / pixelsPerBeat);
      const beat = event.altKey ? raw : snapBeat(raw, snapStep);
      const level = levelAt(box, event.clientY);
      const value = levelToValue(kind, level);
      const index = insertionIndex(base, beat);
      const edit = addPoint(base, beat, value);
      state = {
        pointerId: event.pointerId,
        index,
        isNew: true,
        base,
        pressX: event.clientX,
        pressY: event.clientY,
        startBeat: beat,
        startLevel: level,
        limits: dragLimits(base, index, true),
        moved: true,
        edit,
        beat,
        value,
        gesture: newGesture(),
        range: widenRange({ start: beat, end: beat }, edit),
      };
      shown.preview(edit.points);
      // Added while pressed: heard at once.
      state.gesture.update(gestureRequest(edit.points, state.range));
    }
    event.preventDefault();
    drag.current = state;
    event.currentTarget.setPointerCapture(event.pointerId);
  };

  const onPointerMove = (event: ReactPointerEvent<HTMLDivElement>): void => {
    const state = drag.current;
    const box = area();
    if (state === null || state.pointerId !== event.pointerId || box === null) return;
    const dx = event.clientX - state.pressX;
    const dy = event.clientY - state.pressY;
    if (!state.moved && Math.abs(dx) < DRAG_THRESHOLD_PX && Math.abs(dy) < DRAG_THRESHOLD_PX) return;
    state.moved = true;
    let beat = state.startBeat;
    if (Math.abs(dx) >= DRAG_THRESHOLD_PX) {
      const raw = Math.max(0, state.startBeat + dx / pixelsPerBeat);
      beat = event.altKey ? raw : snapBeat(raw, snapStep);
    }
    beat = Math.min(state.limits.max, Math.max(state.limits.min, beat));
    const level = box.height <= 0 ? state.startLevel : state.startLevel - dy / box.height;
    const value =
      Math.abs(dy) < DRAG_THRESHOLD_PX && !state.isNew
        ? (state.base[state.index]?.value ?? levelToValue(kind, level))
        : levelToValue(kind, level);
    state.beat = beat;
    state.value = value;
    // A new point back on its press beat replaces what is there (as the click did); elsewhere it is
    // inserted and keeps the points at its beat (a neighbour reached by the drag makes a jump with it).
    state.edit = state.isNew
      ? beat === state.startBeat
        ? addPoint(state.base, beat, value)
        : insertPoint(state.base, state.index, beat, value)
      : movePoint(state.base, state.index, beat, value);
    state.range = widenRange(state.range, state.edit);
    shown.preview(state.edit.points);
    state.gesture.update(gestureRequest(state.edit.points, state.range));
  };

  const finish = (event: ReactPointerEvent<HTMLDivElement>, commit: boolean): void => {
    const state = drag.current;
    if (state === null || state.pointerId !== event.pointerId) return;
    drag.current = null;
    const original = state.isNew ? undefined : state.base[state.index];
    const unchanged =
      original !== undefined && original.beat === state.beat && original.value === state.value;
    if (commit && !state.moved && original !== undefined) {
      // A click on a point; the second within DOUBLE_CLICK_MS on the same point deletes it.
      const now = performance.now();
      const previous = lastPointClick.current;
      const samePoint =
        previous !== null && previous.point.beat === original.beat && previous.point.value === original.value;
      if (previous !== null && samePoint && now - previous.time < DOUBLE_CLICK_MS) {
        lastPointClick.current = null;
        send(deletePoint(state.base, state.index));
        return;
      }
      lastPointClick.current = { time: now, point: original };
    } else {
      lastPointClick.current = null;
    }
    if (!commit) {
      // Cancelled: a started gesture ends at the lane it started from (no undo step).
      state.gesture.cancel(gestureRequest(state.base, state.range));
      shown.preview(null);
      return;
    }
    // A started live gesture is always ended, also when the point came back to where it started.
    const end = state.gesture.finish();
    if (end !== undefined) {
      const points = state.edit === null || unchanged ? [...state.base] : state.edit.points;
      send({ points, request: gestureRequest(points, state.range) }, end);
      return;
    }
    if (!state.moved || state.edit === null || unchanged) {
      shown.preview(null);
      return;
    }
    send(state.edit);
  };

  const path = automationPath(kind, points, pixelsPerBeat, timelineWidth);
  return (
    <div
      className="automation-lane"
      data-testid={`automation-lane-${track.id}`}
      data-target={target}
      data-enabled={enabled}
      data-pending={shown.pending || undefined}
      role="group"
      aria-label={`${track.name} automation: ${targetName(target, automation.targets.get(track.id)?.targets)}`}
      title={
        canEdit ? "Click to add a breakpoint, drag to move, double-click to delete (Alt: no snap)" : undefined
      }
      onPointerDown={onPointerDown}
      onPointerMove={onPointerMove}
      onPointerUp={(event) => finish(event, true)}
      onPointerCancel={(event) => finish(event, false)}
      onLostPointerCapture={(event) => finish(event, false)}
      // Double-clicks are handled in the pointer gestures; the arrangement must not see them.
      onDoubleClick={(event) => event.stopPropagation()}
    >
      <div className="automation-area" ref={areaRef}>
        {path === "" ? null : (
          <svg
            className="automation-line"
            viewBox={`0 0 ${String(Math.max(1, timelineWidth))} 100`}
            preserveAspectRatio="none"
            aria-hidden="true"
          >
            <path d={path} vectorEffect="non-scaling-stroke" />
          </svg>
        )}
        {points.map((point, index) => (
          <div
            // Points have no ids; the index is their identity within one lane snapshot.
            key={index}
            className="automation-point"
            data-testid="automation-point"
            data-point-index={index}
            data-beat={point.beat}
            data-value={point.value}
            role="img"
            aria-label={`Breakpoint ${String(index + 1)}: ${formatAutomationValue(kind, point.value)} at beat ${String(Math.round(point.beat * 1000) / 1000)}`}
            title={`${formatAutomationValue(kind, point.value)} at beat ${String(Math.round(point.beat * 1000) / 1000)}`}
            style={{
              left: `${String(point.beat * pixelsPerBeat)}px`,
              top: `${String((1 - valueToLevel(kind, point.value)) * 100)}%`,
            }}
          />
        ))}
      </div>
    </div>
  );
}

function AutomationHeader({
  track,
  target,
  enabled,
  automated,
}: {
  track: Track;
  target: string;
  enabled: boolean;
  automated: boolean;
}) {
  const automation = useContext(AutomationContext);
  if (automation === null) return null;
  const targets = automation.targets.get(track.id)?.targets;
  const automatedIds = new Set(track.automation.map((entry) => entry.target));
  return (
    <div
      className="automation-header"
      data-testid={`automation-header-${track.id}`}
      onPointerDown={(event) => event.stopPropagation()}
      onDoubleClick={(event) => event.stopPropagation()}
    >
      <select
        className="automation-target"
        aria-label={`${track.name} automation target`}
        value={target}
        onChange={(event) => automation.choose(track.id, event.currentTarget.value)}
      >
        {chooserTargets(track, targets).map((id) => (
          <option key={id} value={id}>
            {automatedIds.has(id) ? "● " : ""}
            {targetName(id, targets)}
          </option>
        ))}
      </select>
      {automated && !enabled ? (
        <button
          type="button"
          className="automation-reenable"
          aria-label={`Re-enable ${targetName(target, targets)} automation`}
          title="Re-enable automation"
          disabled={!automation.canEdit}
          onClick={() => void automation.setEnabled(track.id, target, true)}
        >
          Re-enable
        </button>
      ) : null}
    </div>
  );
}

/** The automation row of a track: the lane (timeline column) and its header (header column). */
export function AutomationRow({ track }: { track: Track }) {
  const automation = useContext(AutomationContext);
  if (automation === null) return null;
  const target = shownTarget(
    track,
    automation.chosen.get(track.id),
    automation.targets.get(track.id)?.targets,
  );
  const summary = track.automation.find((entry) => entry.target === target);
  const enabled = summary?.enabled ?? true;
  return (
    <>
      <AutomationEnvelope
        key={target}
        track={track}
        target={target}
        kind={targetKind(target)}
        enabled={enabled}
      />
      <AutomationHeader track={track} target={target} enabled={enabled} automated={summary !== undefined} />
    </>
  );
}
