// Playhead (T-032): a vertical line at the transport position. It reads the position from the transport
// store itself, so a poll (30 Hz while playing) re-renders only this element, not the arrangement.
import { memo } from "react";
import { type TransportStore, useTransportValue } from "../transport/transportStore";

export const Playhead = memo(function Playhead({
  store,
  pixelsPerBeat,
  className,
  testId,
}: {
  store: TransportStore;
  pixelsPerBeat: number;
  className: string;
  testId: string;
}) {
  const position = useTransportValue(store, (state) => state?.position ?? null);
  const playing = useTransportValue(store, (state) => state?.playing ?? false);
  if (position === null) return null;
  return (
    <div
      className={className}
      aria-hidden="true"
      data-testid={testId}
      data-position={position}
      data-playing={playing}
      style={{ transform: `translateX(${String(position * pixelsPerBeat)}px)` }}
    />
  );
});
