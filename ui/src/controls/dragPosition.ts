// Pointer travel to control position (T-161), independent of the DOM so that it can be unit-tested.

/** Shift drags ten times finer. */
export const FINE_DRAG_FACTOR = 0.1;

const clampPosition = (position: number): number => Math.min(1, Math.max(0, position));

/**
 * Follows a relative drag. `travel` is the pointer's distance from the press, as a fraction of the control's whole
 * range; the result is the control's position, which a caller clamps to 0..1. Pressing or releasing Shift during the drag
 * changes only how far later moves go: the position reached so far becomes the new starting point.
 */
export class DragPosition {
  private anchor: number;
  private anchorTravel = 0;
  private lastTravel = 0;

  constructor(
    start: number,
    private fine: boolean,
  ) {
    this.anchor = start;
  }

  move(travel: number, fine: boolean): number {
    if (fine !== this.fine) {
      this.anchor = clampPosition(this.at(this.lastTravel));
      this.anchorTravel = this.lastTravel;
      this.fine = fine;
    }
    this.lastTravel = travel;
    return clampPosition(this.at(travel));
  }

  private at(travel: number): number {
    return this.anchor + (travel - this.anchorTravel) * (this.fine ? FINE_DRAG_FACTOR : 1);
  }
}
