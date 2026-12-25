// A point of a device graph that changes one or two parameters, and one with the wheel (T-163). The rules are those
// of the shared controls (ValueControl), whose drag and wheel gestures it uses:
// - drag: live, one undo step for all values; Shift = ten times finer
// - wheel: live, one undo step, for the point under the pointer, or for the selected point
// - double-click, Delete or Backspace: the defaults of all its parameters, one undo step
// - arrow keys (Shift = fine) along the axes, Page Up / Page Down for the wheel's parameter: one undo step per press
// - keys and the wheel do nothing while the mouse button is held
// The selected (focused) point lies on top. Points that hide each other are reached with Tab, or with a click on
// their names next to the graph (PointName).
import { type CSSProperties, type KeyboardEvent as ReactKeyboardEvent, useRef, useState } from "react";
import { isResetKey } from "../controls/sliderKeys";
import { type DragAxis, useAxesDrag, type ValueScale } from "../controls/useValueDrag";
import { useWheelGesture, WHEEL_CONTROL_ATTRIBUTE } from "../controls/useWheelGesture";
import type { ParameterControl } from "../devices/useParameterControl";
import { batchEntry, runBatch } from "../engine/batch";
import { useGraph } from "./Graph";
import { clampToRange } from "./graphAxis";
import { usePanel } from "./panelContext";

/** The value one key press or wheel notch up (1) or down (-1) from `from`. */
export type StepFunction = (from: number, direction: 1 | -1, fine: boolean) => number;

/** A parameter with a plain value that a point changes with keys or the wheel. */
export interface SteppedParameter {
  control: ParameterControl;
  /** Written before its number, for a parameter without a unit, e.g. "Q". */
  label?: string;
  step: StepFunction;
}

/** A parameter that follows the point along one axis of the graph. */
export interface PointParameter extends SteppedParameter {
  /** Between its values and positions on the graph's axis; see parameterScale. */
  scale: ValueScale;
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
  const controls = all.map(({ control }) => control);
  const restoreDefaults = useRestoreDefaults(controls);

  const axisOf = ({ control, scale }: PointParameter, axis: "x" | "y"): DragAxis => ({
    ...control.plain,
    value: valueOf(control),
    scale,
    axis,
    travelPx: axis === "x" ? graph.width : graph.height,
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

  const onKeyDown = (event: ReactKeyboardEvent): void => {
    if (!canEdit || event.ctrlKey || event.metaKey || event.altKey) return;
    const resets = isResetKey(event);
    const [which, direction] = KEY_STEPS[event.key] ?? [];
    const target = which === "x" ? px : which === "y" ? py : which === "wheel" ? wheel : undefined;
    if (!resets && target === undefined) return;
    event.preventDefault();
    event.stopPropagation();
    if (drag.dragging()) return;
    const turned = finishWheel();
    if (resets) restoreDefaults();
    else if (target !== undefined && direction !== undefined) {
      const { control, step } = target;
      const from = target === wheel ? (turned ?? valueOf(control)) : valueOf(control);
      const next = clampToRange(step(from, direction, event.shiftKey), control.parameter);
      if (next !== from) control.plain.commit(next);
    }
  };

  const left = px === undefined ? graph.x.toPosition(x as number) : px.scale.toPosition(valueOf(px.control));
  const top =
    1 - (py === undefined ? graph.y.toPosition(y as number) : py.scale.toPosition(valueOf(py.control)));
  const main = moved[0]?.control;
  const text = all.map(({ label, control }) =>
    label === undefined ? control.shown.text : `${label} ${control.shown.text}`,
  );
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
        aria-valuetext={text.join(", ")}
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
        }}
        onLostPointerCapture={(event) => {
          drag.handlers.onLostPointerCapture(event);
          setDragged(false);
        }}
        onDoubleClick={(event) => {
          event.stopPropagation();
          finishWheel();
          restoreDefaults();
        }}
        onKeyDown={onKeyDown}
      >
        <span className="graph-point-mark" aria-hidden="true">
          {mark}
        </span>
      </div>
      {/* In the corner away from the point, so that it never hides the curve where one works on it. */}
      <span
        className="graph-point-numbers"
        aria-hidden="true"
        data-side={left < 0.5 ? "right" : "left"}
        data-below={top < 0.3}
      >
        {[...(title === "" ? [] : [title]), ...text].join("  ")}
      </span>
    </>
  );
}

const noPreview = (): void => undefined;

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
