// T-123: the index sent to track.move when tracks and groups are dragged or moved with the keyboard.
import { describe, expect, it } from "vitest";
import { dropIndex, neighbourIndex, trackBlock, type TrackNode } from "../src/arrangement/trackOrder";

/** "G/a" = track a in group G; ids are the names. */
function list(...outline: string[]): TrackNode[] {
  return outline.map((entry) => {
    const [first = "", second] = entry.split("/");
    return second === undefined ? { id: first } : { id: second, parentId: first };
  });
}

/** What track.move does (its schema): takes the block out, inserts it at `index` counted without the block. */
function moved(tracks: readonly TrackNode[], id: string, index: number): string[] {
  const block = trackBlock(tracks, id);
  if (block === null) throw new Error(`no track ${id}`);
  const rest = tracks.filter((_, row) => row < block.start || row >= block.end);
  rest.splice(index, 0, ...tracks.slice(block.start, block.end));
  return rest.map((track) => track.id);
}

/** The order after a drop at every gap, null where nothing happens. */
function drops(tracks: readonly TrackNode[], id: string): (string | null)[] {
  return Array.from({ length: tracks.length + 1 }, (_, gap) => {
    const index = dropIndex(tracks, id, gap);
    return index === null ? null : moved(tracks, id, index).join(" ");
  });
}

const project = list("G", "G/a", "G/b", "C", "D", "E");
const nested = list("A", "G", "G/x", "G/H", "H/h1", "H/h2", "G/y", "Z");

describe("T-123 dropIndex", () => {
  it("reorders tracks without groups", () => {
    const flat = list("1", "2", "3");
    expect(drops(flat, "1")).toEqual([null, null, "2 1 3", "2 3 1"]);
    expect(drops(flat, "3")).toEqual(["3 1 2", "1 3 2", null, null]);
  });

  it("drops a group with its tracks where the gap is; gaps inside it are no move", () => {
    expect(dropIndex(project, "G", 4)).toBe(1);
    expect(drops(project, "G")).toEqual([
      null,
      null,
      null,
      null,
      "C G a b D E",
      "C D G a b E",
      "C D E G a b",
    ]);
    expect(drops(list("C", "D", "G", "G/a"), "G")).toEqual(["G a C D", "C G a D", null, null, null]);
  });

  it("moves an ordinary track past a group, never into it", () => {
    expect(drops(project, "D")).toEqual([
      "D G a b C E",
      null,
      null,
      "G a b D C E",
      null,
      null,
      "G a b C E D",
    ]);
  });

  it("keeps a grouped track in its group", () => {
    expect(drops(project, "a")).toEqual([null, null, null, "G b a C D E", null, null, null]);
    expect(drops(project, "b")).toEqual([null, "G b a C D E", null, null, null, null, null]);
  });

  it("handles nested groups", () => {
    expect(drops(nested, "H")).toEqual([
      null,
      null,
      "A G H h1 h2 x y Z",
      null,
      null,
      null,
      null,
      "A G x y H h1 h2 Z",
      null,
    ]);
    expect(drops(nested, "x")).toEqual([
      null,
      null,
      null,
      null,
      null,
      null,
      "A G H h1 h2 x y Z",
      "A G H h1 h2 y x Z",
      null,
    ]);
    expect(drops(nested, "G").map((order) => order !== null)).toEqual(
      [true, false, false, false, false, false, false, false, true], // above A, below Z
    );
  });

  it("does nothing for an unknown track or gap", () => {
    expect(dropIndex(project, "nope", 0)).toBeNull();
    expect(dropIndex(project, "G", 7)).toBeNull();
    expect(dropIndex(project, "D", -1)).toBeNull();
  });
});

describe("T-123 neighbourIndex", () => {
  const step = (tracks: readonly TrackNode[], id: string, direction: -1 | 1): string | null => {
    const index = neighbourIndex(tracks, id, direction);
    return index === null ? null : moved(tracks, id, index).join(" ");
  };

  it("moves a group past one track, and a track past a whole group", () => {
    expect(step(project, "G", 1)).toBe("C G a b D E");
    expect(step(project, "G", -1)).toBeNull();
    expect(step(project, "C", -1)).toBe("C G a b D E");
    expect(step(project, "C", 1)).toBe("G a b D C E");
    expect(step(project, "E", 1)).toBeNull();
    expect(step(nested, "x", 1)).toBe("A G H h1 h2 x y Z");
    expect(step(nested, "H", 1)).toBe("A G x y H h1 h2 Z");
  });

  it("stops at the edges of the track's group", () => {
    expect(step(project, "a", -1)).toBeNull();
    expect(step(project, "a", 1)).toBe("G b a C D E");
    expect(step(project, "b", 1)).toBeNull();
  });
});
