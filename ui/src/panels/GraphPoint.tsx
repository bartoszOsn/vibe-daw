// A point of a device graph that changes one or two parameters, and one with the wheel (T-163). The rules are those
// of the shared controls (ValueControl), whose drag and wheel gestures it uses:
// - drag: live, one undo step for all values; Shift = ten times finer
// - wheel: live, one undo step, for the point under the pointer, or for the selected point
// - double-click, Delete or Backspace: the defaults of all its parameters, one undo step
// - arrow keys (Shift = fine) along the axes, Page Up / Page Down for the wheel's parameter: one undo step per press
// - a point with a single parameter is a plain slider for the keyboard, as its number field is: every arrow key changes
//   that parameter, up and right to more; Page Up / Page Down take larger steps, Home / End go to the limits
// - keys and the wheel do nothing while the mouse button is held
// The selected (focused) point lies on top. Points that hide each other are reached with Tab, or with a click on
// their names next to the graph (PointName).
import {
  type CSSProperties,
  type KeyboardEvent as ReactKeyboardEvent,
  useEffect,
  useLayoutEffect,
  useRef,
  useState,
} from "react";
import { isResetKey } from "../controls/sliderKeys";
import { useKeysInTurn } from "../controls/useKeysInTurn";
import { type DragAxis, useAxesDrag, type ValueScale } from "../controls/useValueDrag";
import { useWheelGesture, WHEEL_CONTROL_ATTRIBUTE } from "../controls/useWheelGesture";
import type { ParameterControl } from "../devices/useParameterControl";
import { batchEntry, runBatch } from "../engine/batch";
import { useGraph } from "./Graph";
import { clampToRange } from "./graphAxis";
import { usePanel } from "./panelContext";

/** The value `steps` key presses or wheel notches up (above 0) or down (below 0) from `from`. */
export type StepFunction = (from: number, steps: number, fine: boolean) => number;

/** A parameter with a plain value that a point changes with keys or the wheel. */
export interface SteppedParameter {
  control: ParameterControl;
  /** Written before its number, for a parameter without a unit, e.g. "Q". */
  label?: string;
  /** What a screen reader says for its text, if the text alone is unclear, e.g. "4.00 to 1". */
  spoken?: (text: string) => string;
  step: StepFunction;
  /** The least and the most for Home and End, if not the parameter's own limits. */
  ends?: readonly [least: number, most: number];
}

/** A parameter that follows the point along one axis of the graph. */
export interface PointParameter extends SteppedParameter {
  /** Between its values and positions on the graph's axis; see parameterScale. A drag over the whole graph goes
      through all positions. */
  scale: ValueScale;
  /** Where the point stands, as a value of the graph's axis, if that is not the position of `scale`. The point then
      does not stay under the pointer: for a parameter that hardly moves the point in a part of its range. */
  at?: number;
  /** How many times the graph's length the way through all positions of `scale` is; 1 if absent. For an axis that
      shows only the first part of the parameter's range: the drag goes on outside the graph. */
  reach?: number;
}

const pointId = (deviceId: string, name: string): string => `graph-point-${deviceId}-${name}`;

const valueOf = ({ parameter, shown }: ParameterControl): number => shown.value ?? parameter.minValue ?? 0;

const KEY_STEPS: Partial<Record<string, readonly ["x" | "y" | "wheel", 1 | -1]>> = {
  ArrowRight: ["x", 1],
  ArrowLeft: ["x", -1],
  ArrowUp: ["y", 1],
  ArrowDown: ["y", -1],
  PageUp: ["wheel", 1],
  PageDown: ["wheel", -1],
};

/** Page Up / Page Down on a point with a single parameter, in steps of an arrow key. */
const PAGE_STEPS = 8;

/** The value a key of a slider gives for a single parameter, or null for other keys. */
function sliderKeyTarget(
  { key, shiftKey }: ReactKeyboardEvent,
  from: number,
  { control, step, ends }: SteppedParameter,
): number | null {
  switch (key) {
    case "ArrowUp":
    case "ArrowRight":
      return step(from, 1, shiftKey);
    case "ArrowDown":
    case "ArrowLeft":
      return step(from, -1, shiftKey);
    case "PageUp":
      return step(from, PAGE_STEPS, false);
    case "PageDown":
      return step(from, -PAGE_STEPS, false);
    case "Home":
      return ends?.[0] ?? control.parameter.minValue ?? from;
    case "End":
      return ends?.[1] ?? control.parameter.maxValue ?? from;
    default:
      return null;
  }
}

/** Restores the defaults of several parameters as one undo step. */
export function useRestoreDefaults(controls: readonly ParameterControl[]): () => void {
  const { client, device, canEdit, onError } = usePanel();
  return () => {
    const changed = controls.filter(({ defaultTarget }) => defaultTarget !== null);
    if (!canEdit || changed.length === 0) return;
    if (changed.length === 1) {
      changed[0]?.restoreDefault();
      return;
    }
    const entries = changed.flatMap(({ parameter, defaultTarget }) =>
      defaultTarget === null
        ? []
        : [
            batchEntry("device.setParameter", {
              deviceId: device.id,
              parameterId: parameter.id,
              ...defaultTarget,
            }),
          ],
    );
    runBatch(client, "device.setParameter", entries).catch((reason: unknown) =>
      onError(`Could not set ${device.name}: ${reason instanceof Error ? reason.message : String(reason)}`),
    );
  };
}

export function GraphPoint({
  name,
  title = name,
  mark,
  x,
  y,
  wheel,
  color,
  showNumbers = true,
  onDrag,
}: {
  /** Name of the point within the device, e.g. "Mid 1". */
  name: string;
  /** What its numbers are called next to them, if not `name`; "" for nothing. */
  title?: string;
  /** Up to two characters in the point. */
  mark: string;
  /** The parameter along the axis, or the fixed value on it at which the point stays. */
  x: PointParameter | number;
  y: PointParameter | number;
  /** A third parameter, or one of `x` and `y`. */
  wheel?: SteppedParameter;
  /** CSS colour. */
  color: string;
  /** False in a graph so narrow that the box with the point's numbers would hide what one works on (T-169). The numbers
      then stand next to the graph. */
  showNumbers?: boolean;
  /** Called with true when the button goes down on the point, with false when it is released or the point disappears. */
  onDrag?: (dragging: boolean) => void;
}) {
  const { device, canEdit } = usePanel();
  const graph = useGraph();
  const ref = useRef<HTMLDivElement>(null);
  const [dragged, setDragged] = useState(false);
  const px = typeof x === "number" ? undefined : x;
  const py = typeof y === "number" ? undefined : y;
  const moved = [px, py].filter((parameter) => parameter !== undefined);
  const wheelIsThird = wheel !== undefined && moved.every(({ control }) => control !== wheel.control);
  const all: readonly SteppedParameter[] = [...moved, ...(wheelIsThird ? [wheel] : [])];
  const single = all.length === 1 ? all[0] : undefined;
  const controls = all.map(({ control }) => control);
  const restoreDefaults = useRestoreDefaults(controls);

  const axisOf = ({ control, scale, reach = 1 }: PointParameter, axis: "x" | "y"): DragAxis => ({
    ...control.plain,
    value: valueOf(control),
    scale,
    axis,
    travelPx: (axis === "x" ? graph.width : graph.height) * reach,
  });
  const axes = [
    ...(px === undefined ? [] : [axisOf(px, "x")]),
    ...(py === undefined ? [] : [axisOf(py, "y")]),
  ];
  const drag = useAxesDrag(axes, canEdit, ref, () => undefined);
  const wheelStep = (from: number, direction: 1 | -1, fine: boolean): number =>
    wheel === undefined ? from : clampToRange(wheel.step(from, direction, fine), wheel.control.parameter);
  const finishWheel = useWheelGesture(ref, {
    value: wheel === undefined ? 0 : valueOf(wheel.control),
    enabled: canEdit && wheel !== undefined,
    step: wheelStep,
    preview: wheel?.control.plain.preview ?? noPreview,
    commit: (value, gesture) => wheel?.control.plain.commit(value, gesture),
    live: wheel?.control.plain.live,
    dragging: drag.dragging,
    area: graph.plotRef,
  });

  const onDragLatest = useRef(onDrag);
  useLayoutEffect(() => {
    onDragLatest.current = onDrag;
  });
  // An element that disappears during its drag gets no release.
  useEffect(() => () => onDragLatest.current?.(false), []);

  /** What a key does to the point, or null for a key that is not for it. */
  const actionOf = (event: ReactKeyboardEvent): (() => void) | null => {
    if (!canEdit || event.ctrlKey || event.metaKey || event.altKey) return null;
    const resets = isResetKey(event);
    const [which, direction = 1] = KEY_STEPS[event.key] ?? [];
    const target =
      single ?? (which === "x" ? px : which === "y" ? py : which === "wheel" ? wheel : undefined);
    const nextFrom = (from: number): number | null => {
      if (target === undefined) return null;
      return single === undefined
        ? target.step(from, direction, event.shiftKey)
        : sliderKeyTarget(event, from, single);
    };
    if (!resets && (target === undefined || nextFrom(valueOf(target.control)) === null)) return null;
    return () => {
      if (drag.dragging()) return;
      const turned = finishWheel();
      if (resets) restoreDefaults();
      else if (target !== undefined) {
        const { control } = target;
        const from = control === wheel?.control ? (turned ?? valueOf(control)) : valueOf(control);
        const next = clampToRange(nextFrom(from) ?? from, control.parameter);
        if (next !== from) control.plain.commit(next);
      }
    };
  };
  const pointKeys = useKeysInTurn(
    controls.some(({ plain }) => plain.outdated),
    (event) => actionOf(event)?.(),
  );
  const onKeyDown = (event: ReactKeyboardEvent): void => {
    if (pointKeys.holdShortcut(event) || actionOf(event) === null) return;
    event.preventDefault();
    event.stopPropagation();
    pointKeys.onKey(event);
  };

  const positionOn = (axis: ValueScale, on: PointParameter | number): number => {
    const fixed = typeof on === "number" ? on : on.at;
    if (fixed !== undefined) return axis.toPosition(fixed);
    return typeof on === "number" ? 0 : on.scale.toPosition(valueOf(on.control)) * (on.reach ?? 1);
  };
  // At the edge while its place lies outside.
  const left = clampPosition(positionOn(graph.x, x));
  const top = 1 - clampPosition(positionOn(graph.y, y));
  const main = moved[0]?.control;
  const text = all.map(({ label, control }) =>
    label === undefined ? control.shown.text : `${label} ${control.shown.text}`,
  );
  const spoken = all.map(({ spoken, control }, index) => spoken?.(control.shown.text) ?? text[index]);
  return (
    <>
      <div
        ref={ref}
        id={pointId(device.id, name)}
        className="graph-point"
        role="slider"
        tabIndex={canEdit ? 0 : -1}
        aria-label={`${device.name} ${name}`}
        aria-valuemin={main?.parameter.minValue}
        aria-valuemax={main?.parameter.maxValue}
        aria-valuenow={main === undefined ? undefined : valueOf(main)}
        aria-valuetext={spoken.join(", ")}
        aria-orientation={single === undefined ? undefined : px === undefined ? "vertical" : "horizontal"}
        aria-disabled={!canEdit}
        aria-keyshortcuts="Delete"
        data-dragging={dragged}
        data-axis={px === undefined ? "y" : py === undefined ? "x" : "both"}
        {...{ [WHEEL_CONTROL_ATTRIBUTE]: "" }}
        style={{ left: percentOf(left), top: percentOf(top), "--point-color": color } as CSSProperties}
        {...drag.handlers}
        onPointerDown={(event) => {
          finishWheel();
          drag.onPointerDown(event);
          setDragged(drag.dragging());
          onDrag?.(drag.dragging());
        }}
        onLostPointerCapture={(event) => {
          drag.handlers.onLostPointerCapture(event);
          setDragged(false);
          onDrag?.(false);
        }}
        onDoubleClick={(event) => {
          event.stopPropagation();
          finishWheel();
          restoreDefaults();
        }}
        onKeyDown={onKeyDown}
        onBlur={pointKeys.onBlur}
      >
        <span className="graph-point-mark" aria-hidden="true">
          {mark}
        </span>
      </div>
      {/* In the corner away from the point, so that it never hides the curve where one works on it. */}
      {showNumbers ? (
        <span
          className="graph-point-numbers"
          aria-hidden="true"
          data-side={left < 0.5 ? "right" : "left"}
          data-below={top < 0.3}
        >
          {[...(title === "" ? [] : [title]), ...text].join("  ")}
        </span>
      ) : null}
    </>
  );
}

const noPreview = (): void => undefined;

const clampPosition = (position: number): number => Math.min(1, Math.max(0, position));

const percentOf = (position: number): string => `${String(position * 100)}%`;

/** The name of a point next to its numbers: a click selects the point, a double-click restores its defaults. */
export function PointName({
  name,
  color,
  controls,
}: {
  name: string;
  color: string;
  controls: readonly ParameterControl[];
}) {
  const { device, canEdit } = usePanel();
  const restoreDefaults = useRestoreDefaults(controls);
  return (
    <button
      type="button"
      className="point-name"
      disabled={!canEdit}
      title={`Select ${name} in the graph. Double-click for its defaults`}
      onClick={() => document.getElementById(pointId(device.id, name))?.focus()}
      onDoubleClick={restoreDefaults}
    >
      <span className="point-name-dot" style={{ background: color }} aria-hidden="true" />
      {name}
    </button>
  );
}
