// Shared by the tests of the graphical device panels (T-163, T-164): test sounds and their levels, undo steps, the
// traffic of live data, and what a graph shows on the screen.
import { readFileSync, writeFileSync } from "node:fs";
import { join } from "node:path";
import type { Locator, Page } from "@playwright/test";
import type { EngineClient } from "../src/engine/rpcClient";
import { expect } from "./fixtures";

export const RATE = 48000;
/** Mono 32-bit float WAV of sine waves with whole periods per second; `envelope` is a factor over the time in s. */
export function toneFile(
  folder: string,
  seconds: number,
  tones: readonly number[],
  amplitude: number,
  envelope: (time: number) => number = () => 1,
): string {
  const frames = seconds * RATE;
  const file = Buffer.alloc(44 + frames * 4);
  file.write("RIFF", 0);
  file.writeUInt32LE(36 + frames * 4, 4);
  file.write("WAVEfmt ", 8);
  file.writeUInt32LE(16, 16);
  file.writeUInt16LE(3, 20); // IEEE float
  file.writeUInt16LE(1, 22);
  file.writeUInt32LE(RATE, 24);
  file.writeUInt32LE(RATE * 4, 28);
  file.writeUInt16LE(4, 32);
  file.writeUInt16LE(32, 34);
  file.write("data", 36);
  file.writeUInt32LE(frames * 4, 40);
  for (let i = 0; i < frames; i += 1) {
    const sum = tones.reduce((total, hz) => total + Math.sin((2 * Math.PI * hz * i) / RATE), 0);
    file.writeFloatLE(sum * amplitude * envelope(i / RATE), 44 + i * 4);
  }
  const path = join(folder, `tones-${String(tones.length)}.wav`);
  writeFileSync(path, file);
  return path;
}

/** Level in dB of `hz` in the last second of the left channel of a stereo float WAV. */
export function levelIn(path: string, hz: number): number {
  const file = readFileSync(path);
  const data = file.indexOf("data", 12, "latin1");
  const frames = file.readUInt32LE(data + 4) / 8;
  let [re, im] = [0, 0];
  for (let i = frames - RATE; i < frames; i += 1) {
    const sample = file.readFloatLE(data + 8 + i * 8);
    const phase = (2 * Math.PI * hz * i) / RATE;
    re += sample * Math.cos(phase);
    im += sample * Math.sin(phase);
  }
  return 20 * Math.log10(Math.hypot(re, im));
}

export async function set(
  agent: EngineClient,
  deviceId: string,
  values: Record<string, number>,
): Promise<void> {
  for (const [parameterId, value] of Object.entries(values)) {
    await agent.call("device.setParameter", { deviceId, parameterId, value });
  }
}

export const newestStep = async (agent: EngineClient) =>
  (await agent.call("edit.getHistory", {})).undoDescription;

let marks = 0;
/** Records an undo step with a name of its own, to tell what comes after it. */
export async function mark(agent: EngineClient, trackId: string): Promise<string> {
  marks += 1;
  const label = `mark ${String(marks)}`;
  const commands = [{ method: "track.rename", params: { trackId, name: label } }];
  await agent.call("edit.batch", { label, commands });
  return label;
}

/** Exactly one undo step was recorded after `label`. The step stays undone if `undo`, else it is redone. */
export async function expectOneStep(agent: EngineClient, label: string, undo = false): Promise<void> {
  await expect.poll(() => newestStep(agent)).toBe("device.setParameter");
  await agent.call("edit.undo", {});
  expect(await newestStep(agent)).toBe(label);
  if (!undo) await agent.call("edit.redo", {});
}

/** What the page has sent and received about live data. */
export function watchTraffic(page: Page) {
  const watched = new Set<string>();
  const traffic = { watched, sent: [] as string[], messages: 0, messagesOf: new Map<string, number>() };
  page.on("websocket", (socket) => {
    watched.clear(); // the engine ends the watches of a closed connection
    socket.on("framesent", ({ payload }) => {
      const { method, params } = JSON.parse(String(payload)) as {
        method: string;
        params: { deviceId?: string };
      };
      if (method !== "live.watch" && method !== "live.unwatch") return;
      traffic.sent.push(method);
      if (method === "live.watch") watched.add(params.deviceId ?? "");
      else watched.delete(params.deviceId ?? "");
    });
    socket.on("framereceived", ({ payload }) => {
      if (!String(payload).includes('"method":"live.data"')) return;
      const { params } = JSON.parse(String(payload)) as { params: { deviceId?: string } };
      const id = params.deviceId ?? "";
      traffic.messages += 1;
      traffic.messagesOf.set(id, (traffic.messagesOf.get(id) ?? 0) + 1);
    });
  });
  return traffic;
}

/** Number of painted pixels of the spectrum, and a number that changes with the picture. */
export const picture = (canvas: Locator) =>
  canvas.evaluate((element: HTMLCanvasElement) => {
    const { width, height } = element;
    const data = element.getContext("2d")?.getImageData(0, 0, width, height).data ?? [];
    let [painted, sum] = [0, 0];
    for (let i = 3; i < data.length; i += 4) {
      const alpha = data[i] ?? 0;
      if (alpha > 0) painted += 1;
      sum = (sum * 31 + alpha) % 1_000_000_007;
    }
    return { painted, sum };
  });

/** The values a curve shows at positions 0..1 of its x axis, read from the screen; `range` is that of the y axis. */
export const drawnValues = (
  curve: Locator,
  positions: readonly number[],
  [min, max]: readonly [number, number],
): Promise<number[]> =>
  curve.evaluate(
    (path, { positions, min, max }) => {
      const svg = path.closest("svg");
      if (svg === null) throw new Error("no svg");
      const { width, height } = svg.getBoundingClientRect();
      const points = [...(path.getAttribute("d") ?? "").matchAll(/[ML]([\d.]+) (-?[\d.]+)/g)].map(
        (match) => ({
          x: Number(match[1]) / width,
          y: 1 - Number(match[2]) / height,
        }),
      );
      return positions.map((x) => {
        const right = Math.max(
          1,
          points.findIndex((point) => point.x >= x - 1e-6),
        );
        const [a, b] = [points[right - 1], points[right]];
        if (a === undefined || b === undefined) throw new Error(`nothing drawn at ${String(x)}`);
        return min + (max - min) * (a.y + ((b.y - a.y) * (x - a.x)) / (b.x - a.x));
      });
    },
    { positions, min, max },
  );
