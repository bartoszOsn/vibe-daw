// The toolbar's part of a looped clip (T-220): the loop sign, and the notes that lie outside the loop. Those are not
// lost, but nobody hears them and the piano roll shows only the loop, so the toolbar tells how many there are.
import type { Clip } from "@vibe-daw/schema";
import { loopRepeats } from "../arrangement/clipLoop";
import { LoopSign } from "../components/LoopSign";

function formatBeats(beats: number): string {
  const rounded = String(Math.round(beats * 1000) / 1000);
  return `${rounded} ${rounded === "1" ? "beat" : "beats"}`;
}

export function LoopInfo({
  clip,
  outsideCount,
  showsOutside,
  onShowOutside,
}: {
  clip: Clip;
  outsideCount: number;
  showsOutside: boolean;
  onShowOutside: (show: boolean) => void;
}) {
  if (clip.loop === undefined) return null;
  return (
    <>
      <LoopSign
        clip={clip}
        title={`Loop of ${formatBeats(clip.loop.length)}, plays ${loopRepeats(clip) ?? ""}×. A change to a note is heard in every repeat.`}
        testId="pianoroll-loop-sign"
      />
      {outsideCount === 0 && !showsOutside ? null : (
        <button
          type="button"
          aria-pressed={showsOutside}
          title="Notes outside the loop are kept but not heard. Click to show or hide them."
          data-testid="pianoroll-outside-notes"
          onClick={() => onShowOutside(!showsOutside)}
        >
          {outsideCount === 1 ? "1 note" : `${String(outsideCount)} notes`} outside the loop
        </button>
      )}
    </>
  );
}
