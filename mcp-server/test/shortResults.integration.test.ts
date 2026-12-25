// T-208: the size of results on a project with 20 tracks and 200 clips, through the real MCP server and engine.
import type { CallToolResult } from "@modelcontextprotocol/sdk/types.js";
import type { Clip, Project, Track } from "@vibe-daw/schema";
import { afterAll, beforeAll, describe, expect, it } from "vitest";
import { EngineClient } from "../src/engineClient.js";
import { startEngine, startMcp, type McpSession, type RunningEngine } from "./helpers.js";

const TRACKS = 20;
const CLIPS = 200;
/** UTF-8 bytes of the whole result, which has the data twice: as text and as structuredContent. */
const MAX_VOLUME_BYTES = 2_000;
const MAX_BATCH_BYTES = 10_000;

const bytes = (value: unknown): number => Buffer.byteLength(JSON.stringify(value), "utf8");

describe("T-208 results on a project with 20 tracks and 200 clips", () => {
  let engine: RunningEngine;
  let session: McpSession;
  /** The engine without the MCP server in between: what a complete result looks like. */
  let direct: EngineClient;
  let trackIds: string[] = [];

  const callRaw = async (name: string, args: Record<string, unknown> = {}): Promise<CallToolResult> =>
    (await session.client.callTool({ name, arguments: args })) as CallToolResult;

  const call = async <T>(name: string, args: Record<string, unknown> = {}): Promise<T> => {
    const result = await callRaw(name, args);
    expect(result.isError ?? false, JSON.stringify(result.content)).toBe(false);
    return result.structuredContent as T;
  };

  const batch = (commands: object[]): Promise<{ results: Record<"track" | "clip", { id: string }>[] }> =>
    call("batch_edit", { results: "ids", commands });

  beforeAll(async () => {
    engine = await startEngine();
    session = await startMcp({ args: ["--engine-url", engine.url] });
    direct = new EngineClient({ url: engine.url });

    // Built with batches in "ids" mode: the ids they return are enough to go on.
    const created = await batch(
      Array.from({ length: TRACKS }, (_, index) => ({
        method: "create_track",
        params: index === TRACKS - 1 ? { kind: "return", name: "Reverb" } : { kind: "midi", name: `Part ${index}` },
      })),
    );
    trackIds = created.results.map(({ track }) => track.id);
    const sources = trackIds.slice(0, -1);
    await batch(
      sources.flatMap((trackId) => [
        { method: "add_instrument_device", params: { trackId, pluginId: "synth" } },
        { method: "add_effect_device", params: { trackId, pluginId: "eq" } },
        { method: "add_effect_device", params: { trackId, pluginId: "compressor" } },
        { method: "add_send", params: { trackId, returnTrackId: trackIds.at(-1), levelDb: -12 } },
        { method: "set_color_track", params: { trackId, color: "#3FA9F5" } },
      ]),
    );
    const clips = await batch(
      Array.from({ length: CLIPS }, (_, index) => ({
        method: "create_midi_clip",
        params: {
          trackId: sources[index % sources.length],
          start: 4 * Math.floor(index / sources.length),
          length: 4,
          name: `Clip ${index}`,
        },
      })),
    );
    await batch(
      clips.results.map(({ clip }) => ({
        method: "add_notes",
        params: { clipId: clip.id, notes: [{ pitch: 60, start: 0, length: 1, velocity: 100 }] },
      })),
    );
  });

  afterAll(async () => {
    direct.close();
    await session.close();
    await engine.stop();
  });

  const engineProject = async (): Promise<Project> => (await direct.request("project.get", {})) as Project;

  it("T-208 AC1 the result of a volume change is below 2 KB", async () => {
    const project = await engineProject();
    expect(project.tracks).toHaveLength(TRACKS);
    expect(project.tracks.flatMap((track) => track.clips)).toHaveLength(CLIPS);

    const result = await callRaw("set_volume_mixer", { trackId: trackIds[0], volumeDb: -6 });
    const { clips, ...rest } = (await engineProject()).tracks[0] as Track;
    expect(clips).toHaveLength(11);
    expect(result.structuredContent).toEqual({ track: { ...rest, volumeDb: -6, clipCount: clips.length } });
    expect(bytes(result)).toBeLessThan(MAX_VOLUME_BYTES);
  });

  it('T-208 AC1 a batch of 50 changes with "ids" is below 10 KB', async () => {
    const setVolume = (index: number): object => ({
      method: "set_volume_mixer",
      params: { trackId: trackIds[index % TRACKS], volumeDb: -10 - index / 10 },
    });
    const move = (track: Track): object => ({ method: "track.move", params: { trackId: track.id, index: 0 } });
    const volumes = Array.from({ length: 50 }, (_, index) => setVolume(index));
    const result = await callRaw("batch_edit", { commands: volumes, results: "ids" });
    expect(result.structuredContent).toEqual({
      results: volumes.map((_, index) => ({ track: { id: trackIds[index % TRACKS] } })),
    });
    expect(bytes(result)).toBeLessThan(MAX_BATCH_BYTES);

    // Also with changes whose single result lists every track, and with several objects each.
    const { tracks } = await engineProject();
    const mixed = Array.from({ length: 50 }, (_, index) => {
      const track = tracks[index % (TRACKS - 1)] as Track;
      const clip = track.clips[0] as Clip;
      return [
        move(track),
        { method: "adjust_mixer", params: { trackIds, volumeDeltaDb: -0.1 } },
        { method: "update_clip", params: { clipId: clip.id, name: `Changed ${index}` } },
        { method: "transpose_notes", params: { clipId: clip.id, semitones: 1 } },
      ][index % 4] as object;
    });
    const mixedResult = await callRaw("batch_edit", { commands: mixed, results: "ids" });
    expect(mixedResult.isError ?? false, JSON.stringify(mixedResult.content)).toBe(false);
    expect(bytes(mixedResult)).toBeLessThan(MAX_BATCH_BYTES);
  });

  it("T-208 AC2 the default of get_project and list_tracks keeps all information", async () => {
    const project = await engineProject();
    expect(await call("get_project")).toEqual(project);
    expect(await call("list_tracks")).toEqual({ tracks: project.tracks });
  });

  it("T-208 AC2 a track filter and clips: false return exactly the asked parts", async () => {
    const project = await engineProject();
    const wanted = [trackIds[7], trackIds[2]];
    const tracks = project.tracks.filter((track) => wanted.includes(track.id));
    const short = tracks.map(({ clips, ...rest }) => ({ ...rest, clipCount: clips.length }));
    expect(tracks).toHaveLength(2);
    expect(await call("get_project", { trackIds: wanted })).toEqual({ ...project, tracks });
    expect(await call("list_tracks", { trackIds: wanted })).toEqual({ tracks });
    expect(await call("get_project", { trackIds: wanted, clips: false })).toEqual({ ...project, tracks: short });
    expect(await call("list_tracks", { trackIds: wanted, clips: false })).toEqual({ tracks: short });
    expect((await call<Project>("get_project", { clips: false })).tracks).toHaveLength(TRACKS);
  });

  it("T-208 the ids of duplicated tracks and their clips are complete in both modes", async () => {
    const duplicate = { method: "duplicate_track", params: { trackIds: [trackIds[0]] } };
    for (const results of ["full", "ids"]) {
      const before = new Set((await engineProject()).tracks.map((track) => track.id));
      const answer = await call<{ results: { tracks: Track[] }[] }>("batch_edit", { results, commands: [duplicate] });
      const copy = (await engineProject()).tracks.find((track) => !before.has(track.id));
      const returned = answer.results[0]?.tracks[0];
      expect(returned?.id).toBe(copy?.id);
      expect(returned?.clips.map((clip) => clip.id)).toEqual(copy?.clips.map((clip) => clip.id));
      expect(returned?.clips).toHaveLength(11);
      expect(returned?.devices.map((device) => device.id)).toEqual(copy?.devices.map((device) => device.id));
      expect(await call("undo_edit")).toMatchObject({ applied: true });
    }
  });

  it("T-208 a failing batch reports the engine's error in full and changes nothing, gesture included", async () => {
    const before = await engineProject();
    const first = { method: "set_volume_mixer", params: { trackId: trackIds[0], volumeDb: 1 } };
    for (const results of ["full", "ids"]) {
      for (const [entry, error] of [
        [
          { method: "set_volume_mixer", params: { trackId: "nope", volumeDb: 0 } },
          { code: "track_not_found", data: { index: 1, method: "mixer.setVolume" } },
        ],
        [
          { method: "set_volume_mixer", params: { ...first.params, gesture: { id: "g", phase: "begin" } } },
          { code: "invalid_params", data: { index: 1, path: "params.commands[1].params.gesture" } },
        ],
        [
          { method: "list_notes", params: { clipId: "x" } },
          { code: "invalid_params", data: { index: 1, path: "params.commands[1].method" } },
        ],
        [
          { method: "batch_edit", params: { commands: [{ method: "bogus" }] } },
          { code: "invalid_params", data: { index: 1, path: "params.commands[1].method" } },
        ],
        [
          { method: "get_project", params: { trackIds: [] } },
          { code: "invalid_params", data: { index: 1, path: "params.commands[1].method" } },
        ],
      ] as const) {
        const result = await callRaw("batch_edit", { commands: [first, entry], results });
        const [content] = result.content;
        expect(result.isError).toBe(true);
        expect(JSON.parse(content?.type === "text" ? content.text : "")).toMatchObject({ error });
      }
    }
    expect(await engineProject()).toEqual(before);
  });
});
