// T-169: the parts of the drum synth's panel that need no engine. That the drawing is the engine's sound: e2e.
import { readFileSync } from "node:fs";
import { resolve } from "node:path";
import { describe, expect, it } from "vitest";
import { lightOf } from "../src/panels/drumSynth/DrumPads";
import { drumSynthPanel } from "../src/panels/drumSynth/DrumSynthPanel";
import {
  decayStart,
  DRUMS,
  hitLength,
  parameterIdsOf,
  waveformPath,
  waveformTop,
} from "../src/panels/drumSynth/drums";

describe("T-169 the drums of the panel", () => {
  it("are those of the schema, on the keys it names, with 50 parameters", () => {
    const schema = JSON.parse(
      readFileSync(resolve(import.meta.dirname, "../../schema/types/DrumSynthDrum.json"), "utf8"),
    ) as { enum: string[]; description: string };
    expect(DRUMS.map(({ id }) => id)).toEqual(schema.enum);
    for (const { id, note } of DRUMS) expect(schema.description).toContain(`${id} ${String(note)}`);
    expect(new Set(drumSynthPanel.parameterIds).size).toBe(50);
    expect(DRUMS.flatMap(parameterIdsOf)).toHaveLength(50);
  });

  it("are as long as their longest part", () => {
    const values: Record<string, number> = { clapSpread: 10, snareToneDecay: 400 };
    const valueOf = (id: string): number => values[id] ?? 0;
    expect(hitLength("kick", 550, valueOf)).toBe(550);
    expect(hitLength("snare", 280, valueOf)).toBe(400);
    expect(hitLength("snare", 500, valueOf)).toBe(500);
    expect(decayStart("clap", valueOf)).toBe(30);
    expect(hitLength("clap", 280, valueOf)).toBe(310);
  });
});

describe("T-169 the drawing of a waveform", () => {
  it("runs along the highest samples and back along the lowest", () => {
    const path = waveformPath(
      { min: [-0.5, -0.25], max: [0.5, 0.1], lengthMs: 200 },
      (ms) => ms,
      (sample) => 100 * (1 - sample),
    );
    expect(path).toBe("M50.00 50.00L150.00 90.00L150.00 125.00L50.00 150.00Z");
    expect(waveformPath({ min: [], max: [], lengthMs: 0 }, Number, Number)).toBe("");
  });

  it("has a scale that holds every sample and does not shrink for a quiet drum", () => {
    expect(waveformTop("kick", 0)).toBe(0.5);
    expect(waveformTop("kick", 0.36)).toBe(0.5);
    expect(waveformTop("kick", 0.7)).toBe(1);
    expect(waveformTop("cymbal", 0.01)).toBe(0.25);
    expect(waveformTop("cymbal", 0.3)).toBe(0.5);
    expect(waveformTop("openHat", 1.2)).toBe(2);
  });

  it("lights a pad for the softest hit, and brighter for a harder one", () => {
    expect(lightOf(1)).toBeGreaterThan(0.3);
    expect(lightOf(64)).toBeGreaterThan(lightOf(1) + 0.2);
    expect(lightOf(127)).toBe(1);
  });
});
