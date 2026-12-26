// T-166: the marks of the EQ graph over time (LiveMasking), and what can be compared (comparison.ts).
import { readFileSync } from "node:fs";
import type { Track } from "@vibe-daw/schema";
import { describe, expect, it } from "vitest";
import { comparisonOptions, compareWith } from "../src/panels/eq/comparison";
import { withoutGone } from "../src/panels/eq/comparisonChoice";
import { LiveMasking } from "../src/panels/liveMasking";
import { BINS, frequencyAt } from "../src/panels/masking";

const { cases } = JSON.parse(
  readFileSync(new URL("../../tests/fixtures/masking-table.json", import.meta.url), "utf8"),
) as { cases: { name: string; a: number[]; b: number[] }[] };
const spectraOf = (name: string): { a: number[]; b: number[] } => {
  const found = cases.find((entry) => entry.name === name);
  if (found === undefined) throw new Error(`no case ${name}`);
  return found;
};
const shared = spectraOf("shared 200-400 Hz");
const cut = spectraOf("after a cut of 12 dB");
const silence = new Array<number>(BINS).fill(-160);

/** Plays for `ms` with about 30 messages and 60 frames per second; returns the shown marks of every frame. */
function player() {
  const masking = new LiveMasking();
  let now = 0;
  const play = (ms: number, spectra: (now: number) => { a: number[]; b: number[] } | null) => {
    const frames: (readonly number[] | null)[] = [];
    for (const end = now + ms; now < end; now += 1000 / 60) {
      const heard = Math.round((now * 60) / 1000) % 2 === 0 ? spectra(now) : null;
      if (heard !== null) {
        masking.hear(0, heard.a, now);
        masking.hear(1, heard.b, now);
      }
      frames.push(masking.step(now));
    }
    return frames;
  };
  /** Nothing is heard or drawn for `ms`. */
  const pause = (ms: number) => {
    now += ms;
  };
  return { masking, play, pause };
}

const fullyShown = (marks: readonly number[] | null | undefined): number[] =>
  (marks ?? []).flatMap((level, bin) => (level === 1 ? [frequencyAt(bin)] : []));

describe("T-166 marks over time", () => {
  it("T-166 AC1 marks the shared 200-400 Hz, and the mark ends soon after a cut there", () => {
    const { play } = player();
    const marked = fullyShown(play(1500, () => shared).at(-1));
    // The overlap counts against what both have there, as in analysis.masking, so it reaches a little beyond the edges.
    expect(Math.min(...marked)).toBeGreaterThan(170);
    expect(Math.min(...marked)).toBeLessThanOrEqual(200);
    expect(Math.max(...marked)).toBeGreaterThanOrEqual(400);
    expect(Math.max(...marked)).toBeLessThan(470);
    const after = play(4000, () => cut);
    const gone = after.findIndex((marks) => marks === null);
    expect(gone).toBeGreaterThan(0);
    expect(gone / 60).toBeLessThan(3);
    expect(after.slice(gone).every((marks) => marks === null)).toBe(true);
  });

  it("does not flicker with short notes and levels that vary at the limit", () => {
    const { play } = player();
    let seed = 1;
    const random = (): number => (seed = (seed * 16807) % 2147483647) / 2147483647;
    // Hits of 0.2 s twice a second; around 8 dB difference, where an area just begins to count.
    const hits = (now: number) =>
      now % 500 < 200
        ? { a: shared.a, b: shared.b.map((level) => level - 7 + 4 * (random() - 0.5)) }
        : { a: silence, b: silence };
    play(3000, hits);
    const centre = play(10_000, hits).map((marks) => (marks?.[Math.round((BINS - 1) * 0.38)] ?? 0) > 0.5);
    const changes = centre.filter((on, index) => index > 0 && on !== centre[index - 1]).length;
    expect(changes).toBeLessThanOrEqual(1);
  });

  it("ends the marks after the sound, and at once forgets a track that is no longer compared", () => {
    const { masking, play } = player();
    play(1500, () => shared);
    expect(play(4000, () => ({ a: silence, b: silence })).at(-1)).toBeNull();
    expect(fullyShown(play(1500, () => shared).at(-1)).length).toBeGreaterThan(5);
    masking.forget(1);
    expect(play(600, () => null).at(-1)).toBeNull();
  });
});

/** A live spectrum of sounds that fill these ranges and end abruptly. */
const filling = (...ranges: [low: number, high: number, level: number][]): number[] =>
  silence.map((floor, bin) => {
    const hz = frequencyAt(bin);
    return Math.max(floor, ...ranges.map(([low, high, level]) => (hz >= low && hz <= high ? level : floor)));
  });

describe("T-166 how far a mark reaches", () => {
  const ranges = [
    [60, 120],
    [200, 400],
    [350, 490],
    [800, 3200],
    [6000, 12_000],
  ] as const;
  // How much more the rest of both tracks counts than the middle of the shared range. At 18 dB nothing would be marked,
  // as in analysis.masking; shortly before that the edges alone would no longer count.
  const leads = [-20, 0, 8, 12, 13];
  it.each(ranges.flatMap(([low, high]) => leads.map((lead) => ({ low, high, lead }))))(
    "T-166 AC1 covers a shared $low-$high Hz when other sounds lead by $lead dB",
    ({ low, high, lead }) => {
      const beside = (from: number, to: number): [number, number, number] => {
        const octaves = Math.log2(Math.sqrt(from * to) / Math.sqrt(low * high));
        return [from, to, -30 + lead - 3 * octaves];
      };
      const [ownA, ownB] =
        high < 3000 ? [beside(4000, 5000), beside(9000, 12_000)] : [beside(30, 50), beside(150, 250)];
      const { play } = player();
      const spectra = {
        a: filling([low, high, -30], ownA),
        b: filling([low, high, -32], ownB),
      };
      const marked = fullyShown(play(2000, () => spectra).at(-1));
      const bin = frequencyAt(1) / frequencyAt(0);
      expect(Math.min(...marked)).toBeLessThanOrEqual(low * bin);
      expect(Math.max(...marked)).toBeGreaterThanOrEqual(high / bin);
      // At most a twelfth of an octave more.
      expect(Math.min(...marked)).toBeGreaterThan(low / 2 ** (1 / 12));
      expect(Math.max(...marked)).toBeLessThan(high * 2 ** (1 / 12));
    },
  );

  it("ends where one of both ends", () => {
    const { play } = player();
    const spectra = { a: filling([100, 1000, -30]), b: filling([500, 3000, -30]) };
    const marked = fullyShown(play(2000, () => spectra).at(-1));
    expect(Math.min(...marked)).toBeGreaterThan(500 / 2 ** (1 / 12));
    expect(Math.min(...marked)).toBeLessThan(515);
    expect(Math.max(...marked)).toBeGreaterThan(970);
    expect(Math.max(...marked)).toBeLessThan(1000 * 2 ** (1 / 12));
  });
});

describe("T-166 marks after a pause", () => {
  const strongest = (marks: readonly number[] | null | undefined): number => Math.max(0, ...(marks ?? []));

  it("fade in after silence as at the first start", () => {
    const { play, pause } = player();
    const first = play(1000, () => shared).map(strongest);
    play(4000, () => ({ a: silence, b: silence }));
    pause(5000);
    const again = play(1000, () => shared).map(strongest);
    for (const frames of [first, again]) {
      expect(frames.slice(0, 4)).toEqual([0, 0, 0, 0]);
      expect(frames.findIndex((level) => level === 1)).toBeGreaterThan(9);
      expect(frames.at(-1)).toBe(1);
    }
  });

  it("start again after time off screen, without the mark from before", () => {
    const { masking, play, pause } = player();
    expect(strongest(play(1000, () => shared).at(-1))).toBe(1);
    masking.forget(0);
    masking.forget(1);
    pause(5000);
    const again = play(1000, () => shared).map(strongest);
    expect(again.slice(0, 2)).toEqual([0, 0]);
    expect(again.findIndex((level) => level === 1)).toBeGreaterThan(9);
  });

  it("do not flash for a single moment after a pause", () => {
    const { play, pause } = player();
    play(4000, () => ({ a: silence, b: silence }));
    pause(5000);
    const from = play(1, () => shared);
    expect(strongest(from.at(-1))).toBe(0);
  });
});

describe("T-166 what is compared", () => {
  const track = (id: string, more: Partial<Track> = {}): Track =>
    ({ id, name: `T${id}`, kind: "audio", muted: false, soloed: false, ...more }) as Track;
  const tracks = [
    track("1"),
    track("2", { kind: "group" }),
    track("3", { parentId: "2" }),
    track("4", { kind: "return" }),
  ];
  const changed = (id: string, more: Partial<Track>) =>
    tracks.map((entry) => (entry.id === id ? { ...entry, ...more } : entry));

  it("T-166 AC2 lists all other tracks and groups, indented as grouped", () => {
    expect(comparisonOptions(tracks, "1")).toEqual([
      { id: "2", label: "T2" },
      { id: "3", label: "\u2003T3" },
      { id: "4", label: "T4" },
    ]);
    expect(comparisonOptions(tracks, "master")).toHaveLength(4);
  });

  it("does not mark a group against its own tracks, nor anything against the master", () => {
    expect(compareWith(tracks, "1", "3")).toEqual({ otherId: "3", marked: true, note: null });
    expect(compareWith(tracks, "3", "2")).toMatchObject({
      marked: false,
      note: "No marks: T3 is part of T2",
    });
    expect(compareWith(tracks, "2", "3")).toMatchObject({
      marked: false,
      note: "No marks: T3 is part of T2",
    });
    expect(compareWith(tracks, "master", "1")).toMatchObject({
      marked: false,
      note: "No marks: T1 is part of Master",
    });
    expect(compareWith(tracks, "1", "9")).toBeNull();
    expect(compareWith(tracks, "1", null)).toBeNull();
  });

  it("tells which track is silent because of mute or solo", () => {
    expect(compareWith(changed("1", { muted: true }), "1", "3")?.note).toBe("T1 is muted");
    expect(compareWith(changed("2", { muted: true }), "1", "3")?.note).toBe("T3 is muted");
    expect(compareWith(changed("1", { soloed: true }), "1", "3")?.note).toBe("T3 is silent (solo)");
    expect(compareWith(changed("1", { soloed: true }), "1", "4")?.note).toBeNull(); // returns always play
    expect(compareWith(changed("2", { soloed: true }), "3", "1")?.note).toBe("T1 is silent (solo)");
    expect(compareWith(changed("3", { soloed: true }), "1", "2")?.note).toBe("T1 is silent (solo)");
  });

  it("T-166 AC2 drops choices of and for deleted tracks", () => {
    const choices = new Map([
      ["1", "3"],
      ["9", "1"],
      ["3", "8"],
      ["master", "2"],
    ]);
    expect([...withoutGone(choices, tracks)]).toEqual([
      ["1", "3"],
      ["master", "2"],
    ]);
    const kept = new Map([["1", "3"]]);
    expect(withoutGone(kept, tracks)).toBe(kept);
  });
});
