// Integration tests: real headless engine + real MCP server process (dist/main.js) + SDK MCP client.
import { mkdirSync, mkdtempSync, readdirSync, readFileSync, rmSync, statSync, writeFileSync } from "node:fs";
import { tmpdir } from "node:os";
import { dirname, join } from "node:path";
import { ErrorCode, McpError, type CallToolResult } from "@modelcontextprotocol/sdk/types.js";
import {
  commandRegistry,
  type AutomationLane,
  type AutomationTarget,
  type DeviceParameter,
  type DevicePreset,
  type JsonSchema,
  type KeyChange,
  type SamplerSound,
} from "@vibe-daw/schema";
import { afterAll, beforeAll, describe, expect, it } from "vitest";
import {
  SPECTROGRAM_IMAGE_COMMANDS,
  SPECTROGRAM_IMAGE_NOTE,
  spectrogramImageInputSchema,
} from "../src/analysisTools.js";
import { BATCH_COMMAND, BATCH_DESCRIPTION, batchInputSchema } from "../src/batchEdit.js";
import { EngineClient } from "../src/engineClient.js";
import { trackFilterInputSchema } from "../src/shortResults.js";
import { schemaWithToolNames, toolNameForCommand, withToolNames } from "../src/tools.js";
import { readWav } from "./wav.js";
import {
  closedPort,
  engineBinary,
  repoRoot,
  startEngine,
  startMcp,
  type McpSession,
  type RunningEngine,
} from "./helpers.js";

interface Track {
  id: string;
  name: string;
  kind: string;
  parentId?: string;
}

function textOf(result: CallToolResult): string {
  const first = result.content[0];
  if (first?.type !== "text") throw new Error(`expected text content, got ${JSON.stringify(result.content)}`);
  return first.text;
}

/** Calls a tool, expects success and returns the parsed JSON text content. */
async function call(session: McpSession, name: string, args: Record<string, unknown> = {}): Promise<unknown> {
  const result = (await session.client.callTool({ name, arguments: args })) as CallToolResult;
  expect(result.isError ?? false, textOf(result)).toBe(false);
  const parsed: unknown = JSON.parse(textOf(result));
  expect(result.structuredContent).toEqual(parsed);
  return parsed;
}

type TestMidiInput = { id: string; name: string; enabled: boolean };

/**
 * Waits until Tracktion's asynchronous device-list rebuilds have settled and returns the test MIDI input. A rebuild
 * (the start-up MIDI rescan that adds the test MIDI input, or the wave device rebuild after a device change) ends a
 * recording in progress (ADR for T-073), so recording tests start only once the test MIDI input is listed and the
 * MIDI input and audio device lists read the same three times in a row.
 */
async function settledTestMidiInput(session: McpSession): Promise<TestMidiInput> {
  const deadline = Date.now() + 10_000;
  let previous = "";
  let sameReads = 0;
  for (;;) {
    const { inputs } = (await call(session, "list_midi_inputs")) as { inputs: TestMidiInput[] };
    const snapshot = JSON.stringify([inputs, await call(session, "get_audio_devices")]);
    const input = inputs.find((i) => i.name === "Vibe Test MIDI In");
    sameReads = input && snapshot === previous ? sameReads + 1 : 0;
    previous = snapshot;
    if (input && sameReads >= 2) return input;
    if (Date.now() > deadline) throw new Error(`the device lists did not settle: ${snapshot}`);
    await new Promise((resolve) => setTimeout(resolve, 100));
  }
}

/** Commands marked `mcp: true`, read directly from the schema files. */
function mcpCommandsFromSchemaFiles(): string[] {
  const dir = join(repoRoot, "schema", "commands");
  return readdirSync(dir)
    .filter((file) => file.endsWith(".json"))
    .map((file) => JSON.parse(readFileSync(join(dir, file), "utf8")) as { name: string; mcp: boolean })
    .filter((command) => command.mcp)
    .map((command) => command.name);
}

describe("MCP server against a headless engine", () => {
  let engine: RunningEngine | undefined;
  let session: McpSession | undefined;

  beforeAll(async () => {
    engine = await startEngine();
    session = await startMcp({ env: { VIBE_ENGINE_URL: engine.url } });
  });

  afterAll(async () => {
    await session?.close();
    await engine?.stop();
  });

  const mcp = (): McpSession => {
    if (!session) throw new Error("MCP session not started");
    return session;
  };

  it("T-010 AC1 create_track via MCP, then list_tracks returns the new track", async () => {
    const before = (await call(mcp(), "list_tracks")) as { tracks: Track[] };
    const created = (await call(mcp(), "create_track", { kind: "midi", name: "Bass" })) as { track: Track };
    expect(created.track).toMatchObject({ name: "Bass", kind: "midi" });
    expect(typeof created.track.id).toBe("string");

    const after = (await call(mcp(), "list_tracks")) as { tracks: Track[] };
    expect(after.tracks).toHaveLength(before.tracks.length + 1);
    // T-208: create_track returns clipCount instead of the (empty) clips.
    const { clipCount, ...rest } = created.track as Track & { clipCount: number };
    expect(clipCount).toBe(0);
    expect(after.tracks).toContainEqual({ ...rest, clips: [] });

    const project = (await call(mcp(), "get_project")) as { tracks: Track[] };
    expect(project.tracks).toContainEqual({ ...rest, clips: [] });
  });

  it("T-050 the mixer.getMeters tool reports a meter per track and the master", async () => {
    const created = (await call(mcp(), "create_track", { kind: "midi", name: "Meters" })) as { track: Track };
    const meters = (await call(mcp(), toolNameForCommand("mixer.getMeters"))) as {
      tracks: { trackId: string; peakDb: number; rmsDb: number; channels: unknown[] }[];
      master: { peakDb: number; rmsDb: number; channels: unknown[] };
    };
    const meter = meters.tracks.find((t) => t.trackId === created.track.id);
    expect(meter).toBeDefined();
    expect(meter?.channels).toHaveLength(2);
    // Nothing plays: the new track is silent (-160 dBFS = -inf).
    expect(meter?.peakDb).toBe(-160);
    expect(meters.master.channels).toHaveLength(2);
  });

  it("T-127 get_live_data measures a device while a note sounds, and is silent afterwards", async () => {
    const { track } = (await call(mcp(), "create_track", { kind: "midi", name: "Live" })) as { track: Track };
    await call(mcp(), "add_instrument_device", { trackId: track.id });
    const { device } = (await call(mcp(), toolNameForCommand("device.addEffect"), {
      trackId: track.id,
      pluginId: "compressor",
    })) as { device: { id: string } };
    interface LiveData {
      playing: boolean;
      frequencies: number[];
      input: { peakDb: number; spectrum: number[] };
      output: { peakDb: number; spectrum: number[] };
      gainReductionDb: number;
    }
    const measure = async (): Promise<LiveData> =>
      (await call(mcp(), "get_live_data", { deviceId: device.id })) as LiveData;

    await call(mcp(), "note_on_track", { trackId: track.id, pitch: 69, velocity: 127 });
    const loud = await measure();
    expect(loud.playing).toBe(false); // a live note, not the transport
    expect(loud.frequencies).toHaveLength(30);
    expect(loud.input.spectrum).toHaveLength(30);
    expect(loud.input.peakDb).toBeGreaterThan(-40);
    expect(loud.output.peakDb).toBeGreaterThan(-40);
    expect(loud.gainReductionDb).toBeGreaterThanOrEqual(0);

    await call(mcp(), "note_off_track", { trackId: track.id, pitch: 69 });
    await expect.poll(async () => (await measure()).output.peakDb, { timeout: 10_000 }).toBe(-160);
  });

  it("T-041 device parameter tools list, set and undo a parameter of the built-in synth", async () => {
    const created = (await call(mcp(), "create_track", { kind: "midi", name: "Params" })) as { track: Track };
    const added = (await call(mcp(), "add_instrument_device", { trackId: created.track.id })) as {
      device: { id: string; pluginId: string };
    };
    expect(added.device.pluginId).toBe("synth");
    const deviceId = added.device.id;

    const listed = (await call(mcp(), toolNameForCommand("device.listParameters"), { deviceId })) as {
      parameters: DeviceParameter[];
    };
    const level = listed.parameters.find((p) => p.id === "level");
    // One name per meaning: `value` is the plain value (dB), `normalized` the 0..1 position, as in setParameter.
    expect(level).toMatchObject({ name: "Level", text: "0.0 dB", value: 0, minValue: -60, maxValue: 6 });
    expect(level?.normalized).toBeCloseTo(60 / 66, 6);

    const set = (await call(mcp(), toolNameForCommand("device.setParameter"), {
      deviceId,
      parameterId: "level",
      value: -6,
    })) as { parameter: DeviceParameter };
    expect(set.parameter).toMatchObject({ value: -6, text: "-6.0 dB" });
    expect(set.parameter.normalized).toBeCloseTo(54 / 66, 6);
    expect(await call(mcp(), toolNameForCommand("device.getParameter"), { deviceId, parameterId: "level" })).toEqual(
      set,
    );

    expect(await call(mcp(), "undo_edit")).toEqual({ applied: true, description: "device.setParameter" });
    const after = (await call(mcp(), toolNameForCommand("device.getParameter"), {
      deviceId,
      parameterId: "level",
    })) as { parameter: DeviceParameter };
    expect(after.parameter.value).toBe(0);

    // Sending a reported `normalized` back as `normalized` restores the same setting.
    const renormalized = (await call(mcp(), toolNameForCommand("device.setParameter"), {
      deviceId,
      parameterId: "level",
      normalized: set.parameter.normalized,
    })) as { parameter: DeviceParameter };
    expect(renormalized.parameter.value).toBeCloseTo(-6, 4);

    // T-126: the type and default of a parameter, and a value given as text.
    expect(level).toMatchObject({ type: "continuous", defaultValue: 0 });
    const byText = (await call(mcp(), toolNameForCommand("device.setParameter"), {
      deviceId,
      parameterId: "level",
      text: "-12 dB",
    })) as { parameter: DeviceParameter };
    expect(byText.parameter).toMatchObject({ value: -12, text: "-12.0 dB" });
  });

  it("T-077 automation tools list targets, write, read, disable and undo volume automation", async () => {
    const created = (await call(mcp(), "create_track", { kind: "audio", name: "Automated" })) as { track: Track };
    const trackId = created.track.id;

    const targets = (await call(mcp(), toolNameForCommand("automation.listTargets"), { trackId })) as {
      targets: AutomationTarget[];
    };
    expect(targets.targets.map((target) => target.target)).toEqual(["volume", "pan"]);
    expect(targets.targets[0]).toMatchObject({ unit: "dB", minValue: -100, maxValue: 6, pointCount: 0 });

    const points = [
      { beat: 0, value: -100, curve: 0 },
      { beat: 4, value: 0, curve: 0 },
    ];
    const set = (await call(mcp(), toolNameForCommand("automation.setPoints"), {
      trackId,
      target: "volume",
      points: [
        { beat: 4, value: 0 },
        { beat: 0, value: -100 },
      ],
    })) as { lane: AutomationLane };
    expect(set.lane).toEqual({ target: "volume", name: "Volume", unit: "dB", enabled: true, points });
    expect(await call(mcp(), toolNameForCommand("automation.get"), { trackId, target: "volume" })).toEqual(set);

    const project = (await call(mcp(), "get_project")) as { tracks: (Track & { automation: unknown[] })[] };
    expect(project.tracks.find((track) => track.id === trackId)?.automation).toEqual([
      expect.objectContaining({ target: "volume", enabled: true, pointCount: 2 }),
    ]);

    const disabled = (await call(mcp(), toolNameForCommand("automation.setEnabled"), {
      trackId,
      target: "volume",
      enabled: false,
    })) as { lane: AutomationLane };
    expect(disabled.lane.enabled).toBe(false);
    expect(await call(mcp(), "undo_edit")).toEqual({ applied: true, description: "automation.setEnabled" });

    const removed = (await call(mcp(), toolNameForCommand("automation.removePoints"), {
      trackId,
      target: "volume",
    })) as { lane: AutomationLane };
    expect(removed.lane.points).toEqual([]);
    expect(await call(mcp(), "undo_edit")).toEqual({ applied: true, description: "automation.removePoints" });
    expect(await call(mcp(), toolNameForCommand("automation.get"), { trackId, target: "volume" })).toEqual(set);
  });

  it("T-044 AC1 the plugin editor tools fail with not_supported on the headless engine", async () => {
    const created = (await call(mcp(), "create_track", { kind: "midi", name: "Editor" })) as { track: Track };
    const added = (await call(mcp(), "add_instrument_device", { trackId: created.track.id })) as {
      device: { id: string };
    };
    for (const command of ["device.openEditor", "device.closeEditor"]) {
      const result = (await mcp().client.callTool({
        name: toolNameForCommand(command),
        arguments: { deviceId: added.device.id },
      })) as CallToolResult;
      expect(result.isError, command).toBe(true);
      const { error } = JSON.parse(textOf(result)) as { error: { code: string; message: string } };
      expect(error.code, command).toBe("not_supported");
      expect(error.message).toContain("desktop app");
    }
  });

  it("T-072 set_metronome_transport changes the metronome reported by get_transport", async () => {
    type Metronome = { enabled: boolean; countInBars: number; levelDb: number };
    const tool = (await mcp().client.listTools()).tools.find((t) => t.name === "set_metronome_transport");
    expect(tool?.annotations?.readOnlyHint).not.toBe(true);
    expect(Object.keys(tool?.inputSchema.properties ?? {}).sort()).toEqual(["countInBars", "enabled", "levelDb"]);

    // The suite's project is new: the metronome has its defaults.
    const initial = (await call(mcp(), "get_transport")) as { metronome: Metronome };
    expect(initial.metronome).toEqual({ enabled: false, countInBars: 0, levelDb: -6 });

    const set = (await call(mcp(), "set_metronome_transport", { enabled: true, countInBars: 1 })) as {
      metronome: Metronome;
    };
    expect(set.metronome).toEqual({ enabled: true, countInBars: 1, levelDb: -6 });
    await call(mcp(), "set_metronome_transport", { levelDb: -3 });
    const after = (await call(mcp(), "get_transport")) as { metronome: Metronome };
    expect(after.metronome).toEqual({ enabled: true, countInBars: 1, levelDb: -3 });

    // Out of range: a tool error with the engine's invalid_params code.
    const bad = (await mcp().client.callTool({
      name: "set_metronome_transport",
      arguments: { countInBars: 3 },
    })) as CallToolResult;
    expect(bad.isError).toBe(true);
    expect((JSON.parse(textOf(bad)) as { error: { code: string } }).error.code).toBe("invalid_params");
    await call(mcp(), "set_metronome_transport", { enabled: false, countInBars: 0, levelDb: -6 });
  });

  it("T-028 batch_edit runs several commands as one undo step", async () => {
    const before = (await call(mcp(), "list_tracks")) as { tracks: Track[] };
    const batch = (await call(mcp(), "batch_edit", {
      label: "Rhythm section",
      commands: [
        { method: "track.create", params: { kind: "midi", name: "Drums" } },
        { method: "track.create", params: { kind: "audio", name: "Loop" } },
      ],
    })) as { results: { track: Track }[] };
    expect(batch.results.map((result) => result.track.name)).toEqual(["Drums", "Loop"]);
    const after = (await call(mcp(), "list_tracks")) as { tracks: Track[] };
    expect(after.tracks).toHaveLength(before.tracks.length + 2);

    expect(await call(mcp(), "undo_edit")).toEqual({ applied: true, description: "Rhythm section" });
    expect(await call(mcp(), "list_tracks")).toEqual(before);
  });

  it("T-129 AC1 set_key, move_key and remove_key change the key that get_project reports, one undo step each", async () => {
    const keys = async (): Promise<string[]> => {
      const { keyChanges } = (await call(mcp(), "get_project", { clips: false })) as { keyChanges: KeyChange[] };
      return keyChanges.map(({ start, name }) => `${start} ${name}`);
    };
    expect(await keys()).toEqual([]);
    const { keyChange } = (await call(mcp(), "set_key", { root: "A#", scale: "major" })) as { keyChange: KeyChange };
    expect(keyChange).toMatchObject({ start: 0, root: "Bb", notes: ["Bb", "C", "D", "Eb", "F", "G", "A"] });
    await call(mcp(), "set_key", { root: "G", scale: "minor", start: 32 });
    await call(mcp(), "move_key", { keyChangeId: keyChange.id, start: 16 });
    expect(await keys()).toEqual(["16 Bb major", "32 G minor"]);
    const left = (await call(mcp(), "remove_key", { keyChangeId: keyChange.id })) as { keyChanges: KeyChange[] };
    expect(left.keyChanges.map(({ name }) => name)).toEqual(["G minor"]);
    for (const [description, expected] of [
      ["key.remove", ["16 Bb major", "32 G minor"]],
      ["key.move", ["0 Bb major", "32 G minor"]],
      ["key.set", ["0 Bb major"]],
      ["key.set", []],
    ] as const) {
      expect(await call(mcp(), "undo_edit")).toEqual({ applied: true, description });
      expect(await keys()).toEqual(expected);
    }
  });

  it("T-212 AC1 batch_edit builds a track with a clip, notes and a moved copy by reference", async () => {
    interface ClipOf {
      id: string;
      start: number;
    }
    const ref = (command: number, path: string): object => ({ $result: command, path });
    const before = (await call(mcp(), "list_tracks")) as { tracks: Track[] };
    const commands = [
      { method: "create_track", params: { kind: "midi", name: "Keys" } },
      { method: "create_midi_clip", params: { trackId: ref(0, "track.id"), start: 0, length: 4 } },
      {
        method: "add_notes",
        params: { clipId: ref(1, "clip.id"), notes: [{ pitch: 60, start: 0, length: 1, velocity: 100 }] },
      },
      { method: "duplicate_clip", params: { clipId: ref(1, "clip.id"), start: 1000 } },
      { method: "move_clip", params: { clipId: ref(3, "clip.id"), start: 8 } },
    ];
    for (const results of ["ids", "full"]) {
      const batch = (await call(mcp(), "batch_edit", { label: "Keys", results, commands })) as {
        results: { track?: { id: string }; clip?: ClipOf }[];
      };
      const trackId = batch.results[0]?.track?.id;
      const { tracks } = (await call(mcp(), "list_tracks", { trackIds: [trackId] })) as {
        tracks: { name: string; clips: ClipOf[] }[];
      };
      expect(tracks[0]?.name).toBe("Keys");
      expect(tracks[0]?.clips.map(({ id, start }) => ({ id, start }))).toEqual([
        { id: batch.results[1]?.clip?.id, start: 0 },
        { id: batch.results[4]?.clip?.id, start: 8 },
      ]);
      const copy = (await call(mcp(), "list_notes", { clipId: batch.results[3]?.clip?.id })) as { notes: unknown[] };
      expect(copy.notes).toHaveLength(1);

      expect(await call(mcp(), "undo_edit")).toEqual({ applied: true, description: "Keys" });
      expect(await call(mcp(), "list_tracks")).toEqual(before);
    }

    const wrong = (await mcp().client.callTool({
      name: "batch_edit",
      arguments: { commands: [commands[0], { method: "delete_track", params: { trackId: ref(0, "trackId") } }] },
    })) as CallToolResult;
    expect(wrong.isError).toBe(true);
    const { error } = JSON.parse(textOf(wrong)) as { error: { code: string; message: string; data: unknown } };
    expect(error).toMatchObject({ code: "invalid_params", data: { path: "params.commands[1].params.trackId" } });
    expect(error.message).toContain("an object with track");
    expect(await call(mcp(), "list_tracks")).toEqual(before);
  });

  it("T-124 duplicate_track, set_color_track and adjust_mixer work on tracks, one undo step each", async () => {
    await call(mcp(), "new_project");
    const { track } = (await call(mcp(), "create_track", { kind: "midi", name: "Lead" })) as { track: Track };
    await call(mcp(), "set_color_track", { trackId: track.id, color: "#3fa9f5" });
    const { tracks } = (await call(mcp(), "duplicate_track", { trackIds: [track.id] })) as {
      tracks: (Track & { color?: string })[];
    };
    expect(tracks).toMatchObject([{ name: "Lead", kind: "midi", color: "#3FA9F5" }]);
    const copyId = tracks[0]?.id ?? "";
    expect(copyId).not.toBe(track.id);

    const trackIds = [track.id, copyId, "master"];
    const { levels } = (await call(mcp(), "adjust_mixer", { trackIds, volumeDeltaDb: -3 })) as { levels: unknown };
    expect(levels).toEqual(trackIds.map((trackId) => ({ trackId, volumeDb: -3, pan: 0 })));
    await call(mcp(), "undo_edit");
    await call(mcp(), "undo_edit");
    const listed = (await call(mcp(), "list_tracks")) as { tracks: (Track & { volumeDb: number })[] };
    expect(listed.tracks.map(({ id, volumeDb }) => ({ id, volumeDb }))).toEqual([{ id: track.id, volumeDb: 0 }]);
  });

  it("T-010 AC2 tools/list contains exactly the schema commands marked mcp: true (and T-192 describe_tool)", async () => {
    const { tools } = await mcp().client.listTools();
    const names = tools.map((tool) => tool.name).sort();
    const expected = [...mcpCommandsFromSchemaFiles().map(toolNameForCommand), "describe_tool"].sort();
    expect(names).toEqual(expected);
    expect(names).toEqual(expect.arrayContaining(["create_track", "get_project", "list_tracks"]));
    expect(new Set(names).size).toBe(names.length);

    // Each tool carries the command's description, a line about the result (T-192) and the params JSON Schema.
    for (const tool of tools) {
      if (tool.name === "describe_tool") continue;
      const command = Object.values(commandRegistry).find((info) => toolNameForCommand(info.name) === tool.name);
      expect(command, tool.name).toBeDefined();
      if (command && SPECTROGRAM_IMAGE_COMMANDS.has(command.name)) {
        // T-066: analysis tools add the MCP result shape to the description and take spectrogram: true|false|{size}.
        expect(tool.description).toContain(
          `${withToolNames(command.description)}${SPECTROGRAM_IMAGE_NOTE}\n\nReturns {`,
        );
        expect(tool.inputSchema).toEqual(
          schemaWithToolNames(spectrogramImageInputSchema(command.paramsSchema as JsonSchema & { type: "object" })),
        );
        continue;
      }
      if (command?.name === BATCH_COMMAND) {
        // T-208: batch_edit takes tool names, so it has its own description and two more input differences.
        expect(tool.description?.startsWith(`${BATCH_DESCRIPTION}\n\nReturns `)).toBe(true);
        expect(tool.inputSchema).toEqual(
          schemaWithToolNames(batchInputSchema(command.paramsSchema as JsonSchema & { type: "object" })),
        );
        continue;
      }
      expect(tool.description?.startsWith(`${withToolNames(command?.description ?? "")}\n\nReturns `), tool.name).toBe(
        true,
      );
      // T-208: get_project and list_tracks can be limited to some tracks and leave out clips.
      const filtered = ["project.get", "track.list"].includes(command?.name ?? "");
      const params = command?.paramsSchema as JsonSchema & { type: "object" };
      expect(tool.inputSchema).toEqual(schemaWithToolNames(filtered ? trackFilterInputSchema(params) : params));
      expect(tool.inputSchema.type).toBe("object");
    }
  });

  it("T-010 engine errors become tool errors with the engine error code", async () => {
    const result = (await mcp().client.callTool({
      name: "rename_track",
      arguments: { trackId: "no-such-track", name: "X" },
    })) as CallToolResult;
    expect(result.isError).toBe(true);
    const { error } = JSON.parse(textOf(result)) as { error: { code: string; message: string } };
    expect(error.code).toBe("track_not_found");
    expect(error.message.length).toBeGreaterThan(0);

    const invalid = (await mcp().client.callTool({
      name: "create_track",
      arguments: { kind: "piano" },
    })) as CallToolResult;
    expect(invalid.isError).toBe(true);
    expect((JSON.parse(textOf(invalid)) as { error: { code: string } }).error.code).toBe("invalid_params");

    // The server keeps working after errors.
    await call(mcp(), "get_project");
  });

  it("T-010 null for an optional argument is treated as absent", async () => {
    const created = (await call(mcp(), "create_track", { kind: "audio", name: null, index: null })) as {
      track: Track;
    };
    expect(created.track.kind).toBe("audio");
    expect(created.track.name).toMatch(/^Audio \d+$/);
  });

  it("T-123 null for parentId is passed on: move_track takes a track out of its group", async () => {
    const { track } = (await call(mcp(), "create_track", { kind: "midi" })) as { track: Track };
    const { group, tracks } = (await call(mcp(), "group_track", { trackIds: [track.id] })) as {
      group: Track;
      tracks: Track[];
    };
    const index = tracks.findIndex((t) => t.id === track.id); // behind the group: in it, or the first place after it
    const parentAfter = async (args: Record<string, unknown>): Promise<string | undefined> => {
      const moved = (await call(mcp(), "move_track", { trackId: track.id, index, ...args })) as { tracks: Track[] };
      expect(moved.tracks[index]?.id).toBe(track.id);
      return moved.tracks[index]?.parentId;
    };
    expect(await parentAfter({})).toBe(group.id);
    expect(await parentAfter({ parentId: null })).toBeUndefined();
    expect(await parentAfter({ parentId: group.id })).toBe(group.id);
    await call(mcp(), "delete_track", { trackId: group.id });
    const { tracks: left } = (await call(mcp(), "list_tracks")) as { tracks: Track[] };
    expect(left.filter((t) => t.id === group.id || t.id === track.id)).toEqual([]);
  });

  it("T-010 unknown tool is a JSON-RPC InvalidParams protocol error", async () => {
    const unknown = mcp().client.callTool({ name: "no_such_tool", arguments: {} });
    await expect(unknown).rejects.toBeInstanceOf(McpError);
    await expect(unknown).rejects.toMatchObject({ code: ErrorCode.InvalidParams });
    // The server keeps working.
    await call(mcp(), "get_project");
  });
});

describe("MCP server without a reachable engine", () => {
  it("T-010 lists tools and returns engine_unavailable tool errors", async () => {
    const port = await closedPort();
    const session = await startMcp({ args: ["--engine-url", `ws://127.0.0.1:${port}`] });
    try {
      const { tools } = await session.client.listTools();
      expect(tools.length).toBe(mcpCommandsFromSchemaFiles().length + 1); // describe_tool (T-192)
      const result = (await session.client.callTool({ name: "get_project", arguments: {} })) as CallToolResult;
      expect(result.isError).toBe(true);
      const { error } = JSON.parse(textOf(result)) as { error: { code: string; message: string } };
      expect(error.code).toBe("engine_unavailable");
      expect(error.message).toContain(`ws://127.0.0.1:${port}`);
    } finally {
      await session.close();
    }
  });
});

describe("MCP server with --spawn-engine", () => {
  it("T-010 starts its own headless engine and forwards tool calls to it", async () => {
    const session = await startMcp({ args: ["--spawn-engine", engineBinary()] });
    try {
      const project = (await call(session, "get_project")) as { tracks: Track[] };
      expect(project.tracks).toEqual([]);
      await call(session, "create_track", { kind: "midi" });
      const { tracks } = (await call(session, "list_tracks")) as { tracks: Track[] };
      expect(tracks.map((t) => t.name)).toEqual(["MIDI 1"]);
    } finally {
      await session.close();
    }
  });
});

describe("T-089 render_project", () => {
  it("T-089 AC4 render_project is listed as an MCP tool, writes a WAV and leaves the project unchanged", async () => {
    const session = await startMcp({ args: ["--spawn-engine", engineBinary()] });
    const dir = mkdtempSync(join(tmpdir(), "vibe-mcp-render-"));
    try {
      const { tools } = await session.client.listTools();
      const tool = tools.find((t) => t.name === "render_project");
      expect(tool, "render_project tool").toBeDefined();
      expect(tool?.description).toContain(withToolNames(commandRegistry["project.render"].description));
      expect(tool?.annotations?.readOnlyHint).toBe(false);

      await call(session, "create_track", { kind: "midi" });
      const before = await call(session, "get_project");
      const path = join(dir, "mix.wav");
      const result = (await call(session, "render_project", { path, start: 0, end: 4 })) as {
        path: string;
        lengthSamples: number;
        sampleRate: number;
        peakDb: number;
      };
      expect(result).toEqual({ path, lengthSamples: 96000, sampleRate: 48000, peakDb: -200 });
      expect(statSync(path).size).toBeGreaterThan(96000 * 2 * 4);
      expect(await call(session, "get_project")).toEqual(before);

      const relative = (await session.client.callTool({
        name: "render_project",
        arguments: { path: "mix.wav" },
      })) as CallToolResult;
      expect(relative.isError).toBe(true);
      expect(JSON.parse(textOf(relative))).toMatchObject({
        error: { code: "invalid_params", data: { path: "params.path" } },
      });
    } finally {
      await session.close();
      rmSync(dir, { recursive: true, force: true });
    }
  });
});

describe("T-083 export_audio", () => {
  it("T-083 export_audio is listed as an MCP tool and writes a 24-bit WAV of a custom range", async () => {
    const session = await startMcp({ args: ["--spawn-engine", engineBinary()] });
    const dir = mkdtempSync(join(tmpdir(), "vibe-mcp-export-"));
    try {
      const { tools } = await session.client.listTools();
      const tool = tools.find((t) => t.name === "export_audio");
      expect(tool, "export_audio tool").toBeDefined();
      expect(tool?.description).toContain(withToolNames(commandRegistry["export.audio"].description));
      expect(tool?.annotations?.readOnlyHint).toBe(false);

      await call(session, "create_track", { kind: "midi" });
      const before = await call(session, "get_project");
      const path = join(dir, "export.wav");
      const result = await call(session, "export_audio", { path, format: "wav", bitDepth: "24", start: 0, end: 4 });
      expect(result).toEqual({
        path,
        format: "wav",
        sampleRate: 48000,
        bitDepth: "24",
        channels: 2,
        lengthSamples: 96000,
        tailSeconds: 0,
        gainDb: 0,
        peakDb: -200,
        dither: false,
        nonFiniteSamples: 0,
      });
      const wav = readWav(path);
      expect(wav).toMatchObject({ channels: 2, sampleRate: 48000, bitsPerSample: 24, frames: 96000, peak: 0 });
      expect(await call(session, "get_project")).toEqual(before);

      const existingFolder = join(dir, "folder.wav");
      mkdirSync(existingFolder);
      const folder = (await session.client.callTool({
        name: "export_audio",
        arguments: { path: existingFolder, format: "wav" },
      })) as CallToolResult;
      expect(folder.isError).toBe(true);
      expect(JSON.parse(textOf(folder))).toMatchObject({
        error: { code: "invalid_params", data: { path: "params.path" } },
      });
    } finally {
      await session.close();
      rmSync(dir, { recursive: true, force: true });
    }
  });

  it("T-084 export_audio writes a 192 kbps MP3 with an ID3 title and refuses an unsupported bit rate", async () => {
    const session = await startMcp({ args: ["--spawn-engine", engineBinary()] });
    const dir = mkdtempSync(join(tmpdir(), "vibe-mcp-export-mp3-"));
    try {
      await call(session, "create_track", { kind: "midi" });
      const path = join(dir, "export.mp3");
      const result = await call(session, "export_audio", {
        path,
        format: "mp3",
        bitrate: 192,
        sampleRate: 44100,
        title: "Mix",
        start: 0,
        end: 4,
      });
      expect(result).toEqual({
        path,
        format: "mp3",
        sampleRate: 44100,
        bitrate: 192,
        channels: 2,
        lengthSamples: 88200,
        tailSeconds: 0,
        gainDb: 0,
        peakDb: -200,
        dither: false,
        nonFiniteSamples: 0,
      });
      const bytes = readFileSync(path);
      expect(bytes.subarray(0, 3).toString("latin1")).toBe("ID3");
      // ID3v2 size: 4 syncsafe bytes (7 bits each) after "ID3", version and flags.
      const audioStart =
        10 + ((bytes.readUInt8(6) << 21) | (bytes.readUInt8(7) << 14) | (bytes.readUInt8(8) << 7) | bytes.readUInt8(9));
      expect(bytes.readUInt8(audioStart)).toBe(0xff);
      expect(bytes.readUInt8(audioStart + 2) >> 4).toBe(11); // MPEG-1 Layer III bit rate index of 192 kbps

      const bad = (await session.client.callTool({
        name: "export_audio",
        arguments: { path, format: "mp3", bitrate: 256, start: 0, end: 4 },
      })) as CallToolResult;
      expect(bad.isError).toBe(true);
      expect(JSON.parse(textOf(bad))).toMatchObject({
        error: { code: "invalid_params", data: { path: "params.bitrate" } },
      });
    } finally {
      await session.close();
      rmSync(dir, { recursive: true, force: true });
    }
  });
});

describe("T-039 plugin catalogue tools", () => {
  interface PluginInfo {
    id: string;
    name: string;
    category: string;
    format: string;
    builtIn: boolean;
  }

  /** The test VST3 folder of the build the engine binary belongs to (single-config Debug build). */
  function testPluginsDir(): string {
    return (
      process.env["VIBE_TEST_PLUGINS_DIR"] ?? join(dirname(dirname(engineBinary())), "test-plugins", "Debug", "VST3")
    );
  }

  it("T-039 scan_plugins and list_plugins: VibeTestSynth is an instrument, VibeTestGain an effect", async () => {
    const engine = await startEngine();
    const session = await startMcp({ env: { VIBE_ENGINE_URL: engine.url } });
    try {
      const { tools } = await session.client.listTools();
      expect(tools.find((t) => t.name === "scan_plugins")?.annotations?.readOnlyHint).toBe(false);
      expect(tools.find((t) => t.name === "list_plugins")?.annotations?.readOnlyHint).toBe(true);

      const scanned = (await call(session, "scan_plugins", { paths: [testPluginsDir()] })) as {
        plugins: PluginInfo[];
        failed: unknown[];
        complete: boolean;
        remaining: string[];
      };
      expect(scanned.failed).toEqual([]);
      expect(scanned.complete).toBe(true);
      expect(scanned.remaining).toEqual([]);
      const { plugins } = (await call(session, "list_plugins")) as { plugins: PluginInfo[] };
      expect(plugins[0]).toMatchObject({ id: "synth", format: "builtin", category: "instrument", builtIn: true });
      expect(plugins.find((p) => p.name === "VibeTestSynth")).toMatchObject({ format: "vst3", category: "instrument" });
      expect(plugins.find((p) => p.name === "VibeTestGain")).toMatchObject({ format: "vst3", category: "effect" });
    } finally {
      await session.close();
      await engine.stop();
    }
  });

  it("T-148 an agent adds a sample folder, waits for the scan, walks the tree and finds a sample", async () => {
    const samples = mkdtempSync(join(tmpdir(), "vibe-samples-"));
    const engine = await startEngine();
    const session = await startMcp({ env: { VIBE_ENGINE_URL: engine.url } });
    try {
      const { tools } = await session.client.listTools();
      for (const [name, readOnly] of [
        ["get_sample_folders", true],
        ["add_sample_folder", false],
        ["remove_sample_folder", false],
        ["rescan_samples", true],
        ["list_sample_subfolders", true],
        ["search_samples", true],
      ] as const) {
        expect(tools.find((t) => t.name === name)?.annotations?.readOnlyHint, name).toBe(readOnly);
      }

      // A minimal WAV: 480 silent 16-bit mono samples at 48 kHz.
      const wav = Buffer.alloc(44 + 960);
      wav.write("RIFF", 0, "latin1");
      wav.writeUInt32LE(36 + 960, 4);
      wav.write("WAVEfmt ", 8, "latin1");
      wav.writeUInt32LE(16, 16);
      wav.writeUInt16LE(1, 20);
      wav.writeUInt16LE(1, 22);
      wav.writeUInt32LE(48000, 24);
      wav.writeUInt32LE(96000, 28);
      wav.writeUInt16LE(2, 32);
      wav.writeUInt16LE(16, 34);
      wav.write("data", 36, "latin1");
      wav.writeUInt32LE(960, 40);
      mkdirSync(join(samples, "Drums"));
      writeFileSync(join(samples, "Drums", "Kick 808.wav"), wav);

      await call(session, "add_sample_folder", { path: samples });
      await expect
        .poll(async () => call(session, "get_sample_folders"), { timeout: 15_000 })
        .toMatchObject({ scanning: false, folders: [{ state: "ready", fileCount: 1 }] });
      const tree = (await call(session, "list_sample_subfolders", { path: samples })) as {
        folders: { path: string }[];
      };
      expect(tree.folders).toMatchObject([{ name: "Drums", fileCount: 1, subfolderCount: 0 }]);
      expect(await call(session, "search_samples", { query: "808 kick", folder: tree.folders[0]?.path })).toMatchObject(
        {
          total: 1,
          files: [{ name: "Kick 808.wav", format: "wav", lengthSeconds: 0.01, sampleRate: 48000, channels: 1 }],
        },
      );
      expect(await call(session, "remove_sample_folder", { path: samples })).toMatchObject({ folders: [] });
    } finally {
      await session.close();
      await engine.stop();
      rmSync(samples, { recursive: true, force: true });
    }
  });

  it("T-042 list_presets_device and load_preset_device: VibeTestSynth's programs, undoable", async () => {
    const engine = await startEngine();
    const session = await startMcp({ env: { VIBE_ENGINE_URL: engine.url } });
    try {
      const { tools } = await session.client.listTools();
      expect(tools.find((t) => t.name === "list_presets_device")?.annotations?.readOnlyHint).toBe(true);
      expect(tools.find((t) => t.name === "load_preset_device")?.annotations?.readOnlyHint).toBe(false);

      await call(session, "scan_plugins", { paths: [testPluginsDir()] });
      await call(session, "new_project", {});
      const { plugins } = (await call(session, "list_plugins")) as { plugins: PluginInfo[] };
      const synthId = plugins.find((p) => p.name === "VibeTestSynth")?.id;
      expect(synthId).toBeDefined();
      const created = (await call(session, "create_track", { kind: "midi", name: "Presets" })) as { track: Track };
      const added = (await call(session, "add_instrument_device", {
        trackId: created.track.id,
        pluginId: synthId,
      })) as { device: { id: string } };
      const deviceId = added.device.id;

      const listed = (await call(session, "list_presets_device", { deviceId })) as { presets: DevicePreset[] };
      expect(listed.presets.filter((p) => p.kind === "program")).toEqual([
        { id: "program:0", name: "Default", kind: "program" },
        { id: "program:1", name: "Quiet", kind: "program" },
      ]);

      const gain = async (): Promise<number> => {
        const { parameters } = (await call(session, "list_parameters_device", { deviceId })) as {
          parameters: DeviceParameter[];
        };
        const found = parameters.find((p) => p.name === "Gain");
        expect(found).toBeDefined();
        return found?.normalized ?? -1;
      };
      expect(await gain()).toBeCloseTo(0.5, 6);
      expect(await call(session, "load_preset_device", { deviceId, presetId: "program:1" })).toEqual({
        deviceId,
        preset: { id: "program:1", name: "Quiet", kind: "program" },
      });
      expect(await gain()).toBeCloseTo(0.125, 6);
      expect(await call(session, "undo_edit")).toEqual({ applied: true, description: "device.loadPreset" });
      expect(await gain()).toBeCloseTo(0.5, 6);
    } finally {
      await session.close();
      await engine.stop();
    }
  });
  it("T-045 set_sounds_sampler and get_sounds_sampler: a sampler keeps its imported sample, undoable", async () => {
    const engine = await startEngine();
    const session = await startMcp({ env: { VIBE_ENGINE_URL: engine.url } });
    const dir = mkdtempSync(join(tmpdir(), "vibe-mcp-sampler-"));
    try {
      const { tools } = await session.client.listTools();
      expect(tools.find((t) => t.name === "set_sounds_sampler")?.annotations?.readOnlyHint).toBe(false);
      expect(tools.find((t) => t.name === "get_sounds_sampler")?.annotations?.readOnlyHint).toBe(true);

      // 0.1 s of a 48 kHz mono 16-bit square wave.
      const frames = 4800;
      const wav = Buffer.alloc(44 + frames * 2);
      wav.write("RIFF", 0, "ascii");
      wav.writeUInt32LE(36 + frames * 2, 4);
      wav.write("WAVEfmt ", 8, "ascii");
      wav.writeUInt32LE(16, 16);
      wav.writeUInt16LE(1, 20);
      wav.writeUInt16LE(1, 22);
      wav.writeUInt32LE(48000, 24);
      wav.writeUInt32LE(96000, 28);
      wav.writeUInt16LE(2, 32);
      wav.writeUInt16LE(16, 34);
      wav.write("data", 36, "ascii");
      wav.writeUInt32LE(frames * 2, 40);
      for (let i = 0; i < frames; i++) wav.writeInt16LE(Math.floor(i / 24) % 2 === 0 ? 8000 : -8000, 44 + i * 2);
      const filePath = join(dir, "snare.wav");
      writeFileSync(filePath, wav);

      await call(session, "new_project", {});
      const created = (await call(session, "create_track", { kind: "midi", name: "Drums" })) as { track: Track };
      const added = (await call(session, "add_instrument_device", {
        trackId: created.track.id,
        pluginId: "sampler",
      })) as { device: { id: string; pluginId: string; name: string } };
      expect(added.device).toMatchObject({ pluginId: "sampler", name: "Sampler" });
      const deviceId = added.device.id;

      const set = (await call(session, "set_sounds_sampler", {
        deviceId,
        sounds: [{ filePath, rootNote: 38, lowNote: 38, highNote: 38 }],
      })) as { sounds: SamplerSound[] };
      expect(set.sounds).toHaveLength(1);
      expect(set.sounds[0]).toMatchObject({ name: "snare", rootNote: 38, lowNote: 38, highNote: 38, gainDb: 0 });
      expect(set.sounds[0]?.audioFile).toMatch(/^audio\/[0-9a-f]{64}\.wav$/);
      expect(await call(session, "get_sounds_sampler", { deviceId })).toEqual({ deviceId, sounds: set.sounds });

      expect(await call(session, "undo_edit")).toEqual({ applied: true, description: "sampler.setSounds" });
      expect(await call(session, "get_sounds_sampler", { deviceId })).toEqual({ deviceId, sounds: [] });
    } finally {
      rmSync(dir, { recursive: true, force: true });
      await session.close();
      await engine.stop();
    }
  });
});

describe("T-079 project version tools", () => {
  it("T-079 save_version, list_versions and switch_version keep and restore project states", async () => {
    const session = await startMcp({ args: ["--spawn-engine", engineBinary()] });
    const dir = mkdtempSync(join(tmpdir(), "vibe-mcp-versions-"));
    try {
      const { tools } = await session.client.listTools();
      for (const [command, readOnly] of [
        ["version.save", false],
        ["version.list", true],
        ["version.switch", false],
      ] as const) {
        const tool = tools.find((t) => t.name === toolNameForCommand(command));
        expect(tool, command).toBeDefined();
        expect(tool?.annotations?.readOnlyHint).toBe(readOnly);
      }
      expect(toolNameForCommand("version.list")).toBe("list_versions");

      await call(session, "new_project");
      const unsaved = (await session.client.callTool({ name: "list_versions", arguments: {} })) as CallToolResult;
      expect(unsaved.isError).toBe(true);
      expect(JSON.parse(textOf(unsaved))).toMatchObject({ error: { code: "no_path" } });

      await call(session, "save_project", { path: join(dir, "song.vibe") });
      const v1 = (await call(session, "save_version", { name: "at 120" })) as { version: { id: string } };
      expect(v1.version).toMatchObject({ id: "v1", name: "at 120", auto: false });
      const v1Project = await call(session, "get_project");

      await call(session, "set_tempo_transport", { tempoBpm: 90 });
      const switched = (await call(session, "switch_version", { id: "v1" })) as {
        project: unknown;
        autoVersion?: { id: string; auto: boolean; parent?: string };
      };
      expect(switched.autoVersion).toMatchObject({ id: "v2", auto: true, parent: "v1" });
      expect(switched.project).toEqual(v1Project);

      const list = (await call(session, "list_versions")) as { versions: { id: string }[]; current?: string };
      expect(list.versions.map((v) => v.id)).toEqual(["v1", "v2"]);
      expect(list.current).toBe("v1");

      const missing = (await session.client.callTool({
        name: "switch_version",
        arguments: { id: "v9" },
      })) as CallToolResult;
      expect(missing.isError).toBe(true);
      expect(JSON.parse(textOf(missing))).toMatchObject({
        error: { code: "version_not_found", data: { versionId: "v9" } },
      });
    } finally {
      await session.close();
      rmSync(dir, { recursive: true, force: true });
    }
  });
});

describe("T-081 version diff tool", () => {
  it("T-081 diff_versions lists the changes between two versions and against the current state", async () => {
    const session = await startMcp({ args: ["--spawn-engine", engineBinary()] });
    const dir = mkdtempSync(join(tmpdir(), "vibe-mcp-diff-"));
    try {
      expect(toolNameForCommand("version.diff")).toBe("diff_versions");
      const { tools } = await session.client.listTools();
      const tool = tools.find((t) => t.name === "diff_versions");
      expect(tool).toBeDefined();
      expect(tool?.annotations?.readOnlyHint).toBe(true);

      await call(session, "new_project");
      await call(session, "save_project", { path: join(dir, "song.vibe") });
      await call(session, "save_version", { name: "at 120" });
      await call(session, "set_tempo_transport", { tempoBpm: 100 });
      await call(session, "create_track", { kind: "midi", name: "Pads" });
      await call(session, "save_version", { name: "slower, pads" });

      type Diff = { summary: string; changeCount: number; truncated: boolean; changes: { kind: string }[] };
      const diff = (await call(session, "diff_versions", { from: "v1", to: "v2" })) as Diff;
      expect(diff.summary).toBe("Tempo 120 to 100 BPM, 1 track added.");
      expect(diff.changes.map((c) => c.kind).sort()).toEqual(["tempo", "trackAdded"]);
      expect(diff.changeCount).toBe(2);
      expect(diff.truncated).toBe(false);

      const same = (await call(session, "diff_versions", { from: "v2", to: "current" })) as Diff;
      expect(same).toMatchObject({ summary: "No changes", changeCount: 0, changes: [] });

      const missing = (await session.client.callTool({
        name: "diff_versions",
        arguments: { from: "v1", to: "v7" },
      })) as CallToolResult;
      expect(missing.isError).toBe(true);
      expect(JSON.parse(textOf(missing))).toMatchObject({
        error: { code: "version_not_found", data: { versionId: "v7" } },
      });
    } finally {
      await session.close();
      rmSync(dir, { recursive: true, force: true });
    }
  });
});

describe("T-080 A/B comparison tools", () => {
  it("T-080 AC1 toggle_ab_version during headless playback swaps the project and playback continues from the same position (±50 ms)", async () => {
    const session = await startMcp({ args: ["--spawn-engine", engineBinary()] });
    const dir = mkdtempSync(join(tmpdir(), "vibe-mcp-ab-"));
    try {
      expect(toolNameForCommand("version.setAB")).toBe("set_ab_version");
      expect(toolNameForCommand("version.toggleAB")).toBe("toggle_ab_version");

      await call(session, "new_project", { tempoBpm: 120 });
      await call(session, "create_track", { kind: "midi", name: "Lead" });
      await call(session, "save_project", { path: join(dir, "ab.vibe") });
      await call(session, "save_version", { name: "A" });
      const aProject = (await call(session, "get_project")) as Record<string, unknown>;
      await call(session, "create_track", { kind: "audio", name: "Vox" });
      await call(session, "save_version", { name: "B" });

      const unset = (await session.client.callTool({ name: "toggle_ab_version", arguments: {} })) as CallToolResult;
      expect(unset.isError).toBe(true);
      expect(JSON.parse(textOf(unset))).toMatchObject({ error: { code: "ab_not_set" } });

      const set = (await call(session, "set_ab_version", { a: "v1", b: "v2" })) as { ab: unknown };
      expect(set.ab).toEqual({ a: "v1", b: "v2", active: "b" });

      await call(session, "play_transport");
      await new Promise((resolve) => setTimeout(resolve, 500));

      type Transport = { playing: boolean; positionSeconds: number; ab?: { active?: string } };
      // The time of a reading: the middle of the call.
      const timedTransport = async (): Promise<{ transport: Transport; at: number }> => {
        const started = performance.now();
        const transport = (await call(session, "get_transport")) as Transport;
        return { transport, at: (started + performance.now()) / 2 };
      };
      const { transport: before, at: beforeAt } = await timedTransport();
      expect(before.playing).toBe(true);
      const toggled = (await call(session, "toggle_ab_version")) as {
        project: { tracks: unknown[]; ab?: unknown };
        transport: Transport;
        ab: unknown;
      };
      expect(toggled.ab).toEqual({ a: "v1", b: "v2", active: "a" });
      expect(toggled.transport.playing).toBe(true);
      // Both versions are at 120 BPM. The real discontinuity: the playhead of the new version against where
      // uninterrupted playback would be (the old position plus the wall time elapsed).
      await new Promise((resolve) => setTimeout(resolve, 150));
      const { transport: resumed, at: resumedAt } = await timedTransport();
      const discontinuity = resumed.positionSeconds - before.positionSeconds - (resumedAt - beforeAt) / 1000;
      expect(resumed.playing).toBe(true);
      expect(Math.abs(discontinuity)).toBeLessThanOrEqual(0.05);
      const aState = (await call(session, "get_project")) as Record<string, unknown>;
      expect(aState["ab"]).toEqual(toggled.ab);
      for (const snapshot of [aState, aProject]) {
        delete snapshot["dirty"];
        delete snapshot["ab"];
      }
      expect(aState).toEqual(aProject);
      const after = (await call(session, "get_transport")) as Transport;
      expect(after.playing).toBe(true);
      expect(after.ab?.active).toBe("a");
      await call(session, "stop_transport");
    } finally {
      await session.close();
      rmSync(dir, { recursive: true, force: true });
    }
  });
});

describe("T-070 audio and MIDI device tools", () => {
  let engine: RunningEngine | undefined;
  let session: McpSession | undefined;

  beforeAll(async () => {
    engine = await startEngine(["--test-devices"]);
    session = await startMcp({ env: { VIBE_ENGINE_URL: engine.url } });
  });

  afterAll(async () => {
    await session?.close();
    await engine?.stop();
  });

  const mcp = (): McpSession => {
    if (!session) throw new Error("MCP session not started");
    return session;
  };

  interface Devices {
    types: { name: string; outputDevices: string[]; inputDevices: string[] }[];
    current?: { type: string; sampleRate: number; bufferSize: number; inputChannels: string[] };
    sampleRates: number[];
    bufferSizes: number[];
  }

  it("T-070 the device tools are listed with read-only hints for the queries", async () => {
    const { tools } = await mcp().client.listTools();
    const byName = new Map(tools.map((tool) => [tool.name, tool]));
    for (const [name, readOnly] of [
      ["get_audio_devices", true],
      ["set_audio_device", false],
      ["list_midi_inputs", true],
      ["set_midi_input_enabled", false],
    ] as const) {
      expect(byName.get(name)?.annotations?.readOnlyHint, name).toBe(readOnly);
    }
  });

  it("T-070 AC1 set_audio_device selects the test device at 48 kHz / 256 and get_audio_devices reports it", async () => {
    await call(mcp(), "set_audio_device", { type: "Vibe Null", sampleRate: 44100, bufferSize: 512 });
    const selected = (await call(mcp(), "set_audio_device", {
      type: "Vibe Test",
      sampleRate: 48000,
      bufferSize: 256,
    })) as Devices;
    const devices = (await call(mcp(), "get_audio_devices")) as Devices;
    expect(selected).toEqual(devices);
    expect(devices.current).toMatchObject({ type: "Vibe Test", sampleRate: 48000, bufferSize: 256 });
    expect(devices.current?.inputChannels).toEqual(["Test In 1", "Test In 2"]);
    expect(devices.types.map((t) => t.name).sort()).toEqual(["Vibe Null", "Vibe Test"]);
  });

  it("T-070 AC3 an unsupported sample rate is an invalid_params tool error and keeps the device", async () => {
    const before = (await call(mcp(), "get_audio_devices")) as Devices;
    const result = (await mcp().client.callTool({
      name: "set_audio_device",
      arguments: { sampleRate: 12345 },
    })) as CallToolResult;
    expect(result.isError).toBe(true);
    const { error } = JSON.parse(textOf(result)) as { error: { code: string; data: { supported: number[] } } };
    expect(error.code).toBe("invalid_params");
    expect(error.data.supported).toEqual(before.sampleRates);
    expect(await call(mcp(), "get_audio_devices")).toEqual(before);
  });

  it("T-071 set_input_track, set_monitor_track and set_armed_track change the track in get_project", async () => {
    type TrackInput = { audioChannels?: string[]; midiInput?: string; available: boolean };
    type InputTrack = { id: string; input?: TrackInput; monitor: string; armed: boolean };
    await call(mcp(), "new_project");
    await call(mcp(), "set_audio_device", { type: "Vibe Test" });
    const { track } = (await call(mcp(), "create_track", { kind: "audio" })) as { track: InputTrack };
    expect(track.input).toBeUndefined();
    expect(track).toMatchObject({ monitor: "auto", armed: false });

    const channels = ["Test In 1", "Test In 2"];
    const withInput = (await call(mcp(), "set_input_track", { trackId: track.id, audioChannels: channels })) as {
      track: InputTrack;
    };
    expect(withInput.track.input).toEqual({ audioChannels: channels, available: true });
    await call(mcp(), "set_monitor_track", { trackId: track.id, monitor: "in" });
    await call(mcp(), "set_armed_track", { trackId: track.id, armed: true });
    const { tracks } = (await call(mcp(), "get_project")) as { tracks: InputTrack[] };
    expect(tracks.find((t) => t.id === track.id)).toMatchObject({
      input: { audioChannels: channels, available: true },
      monitor: "in",
      armed: true,
    });

    // Undo reverts the monitor but not the arm (not undoable).
    expect(await call(mcp(), "undo_edit")).toEqual({ applied: true, description: "track.setMonitor" });
    const after = (await call(mcp(), "get_project")) as { tracks: InputTrack[] };
    expect(after.tracks.find((t) => t.id === track.id)).toMatchObject({ monitor: "auto", armed: true });

    const bad = (await mcp().client.callTool({
      name: "set_input_track",
      arguments: { trackId: track.id, audioChannels: ["Test In 2", "Test In 1"] },
    })) as CallToolResult;
    expect(bad.isError).toBe(true);
    const { error } = JSON.parse(textOf(bad)) as { error: { code: string; data: { supported: string[][] } } };
    expect(error.code).toBe("invalid_params");
    expect(error.data.supported).toEqual([["Test In 1"], ["Test In 2"], channels]);
  });

  it("T-073 record_transport records the armed track and stop_transport finishes the take as one undo step", async () => {
    type Recording = { active: boolean; startBeat?: number; currentBeat?: number; trackIds: string[] };
    type ClipTrack = { id: string; clips: { kind: string; audioFile?: string; start: number }[] };
    const tool = (await mcp().client.listTools()).tools.find((t) => t.name === "record_transport");
    expect(tool?.annotations?.readOnlyHint).toBe(false);

    await call(mcp(), "new_project");
    await call(mcp(), "set_audio_device", { type: "Vibe Test" });
    const { track } = (await call(mcp(), "create_track", { kind: "audio" })) as { track: ClipTrack };
    // Tracktion rebuilds its device lists asynchronously after start-up and device changes, which would end a
    // recording in progress: let them settle first.
    await settledTestMidiInput(mcp());

    // Nothing armed: a not_supported tool error that records nothing.
    const refused = (await mcp().client.callTool({ name: "record_transport", arguments: {} })) as CallToolResult;
    expect(refused.isError).toBe(true);
    const { error } = JSON.parse(textOf(refused)) as { error: { code: string; data: { reason: string } } };
    expect(error).toMatchObject({ code: "not_supported", data: { reason: "nothing_armed" } });

    await call(mcp(), "set_input_track", { trackId: track.id, audioChannels: ["Test In 1"] });
    await call(mcp(), "set_armed_track", { trackId: track.id, armed: true });
    const started = (await call(mcp(), "record_transport")) as { recording: Recording; playing: boolean };
    expect(started.recording).toMatchObject({ active: true, startBeat: 0, trackIds: [track.id] });
    const deadline = Date.now() + 10_000;
    let recording = started.recording;
    while ((recording.currentBeat ?? 0) < 1 && Date.now() < deadline) {
      await new Promise((resolve) => setTimeout(resolve, 50));
      recording = ((await call(mcp(), "get_transport")) as { recording: Recording }).recording;
    }
    expect(recording.active).toBe(true);
    expect(recording.currentBeat).toBeGreaterThanOrEqual(1);

    const stopped = (await call(mcp(), "stop_transport")) as { recording: Recording };
    expect(stopped.recording).toEqual({ active: false, trackIds: [] });
    const { tracks } = (await call(mcp(), "get_project")) as { tracks: ClipTrack[] };
    const clips = tracks.find((t) => t.id === track.id)?.clips ?? [];
    expect(clips).toHaveLength(1);
    expect(clips[0]).toMatchObject({ kind: "audio", start: 0 });
    expect(clips[0]?.audioFile).toMatch(/^audio\/[0-9a-f]{64}\.wav$/);
    expect(await call(mcp(), "undo_edit")).toEqual({ applied: true, description: "transport.record" });
  });

  it("T-074 record_transport records the notes played on an armed MIDI track into one new MIDI clip", async () => {
    type RecordedNote = { pitch: number; start: number; length: number; velocity: number; held: boolean };
    type Progress = { takes: { trackId: string; notes?: RecordedNote[] }[] };
    type ClipTrack = { id: string; clips: { id: string; kind: string; noteCount?: number }[] };
    await call(mcp(), "new_project");
    await call(mcp(), "set_audio_device", { type: "Vibe Test" });
    const { track } = (await call(mcp(), "create_track", { kind: "midi" })) as { track: ClipTrack };
    const input = await settledTestMidiInput(mcp()); // device-list rebuilds would end the take (T-073)
    await call(mcp(), "set_input_track", { trackId: track.id, midiInput: input.id });
    await call(mcp(), "set_armed_track", { trackId: track.id, armed: true });

    // The test MIDI input is played over the engine's own RPC (test.injectMidi is not an MCP tool).
    if (!engine) throw new Error("engine not started");
    const engineClient = new EngineClient({ url: engine.url });
    try {
      let notesSoFar: RecordedNote[] = [];
      engineClient.onNotification((method, params) => {
        if (method !== "transport.recordingProgress") return;
        notesSoFar = (params as Progress).takes.find((t) => t.trackId === track.id)?.notes ?? notesSoFar;
      });
      await engineClient.call("project.get", {}); // connected and registered for notifications

      const started = (await call(mcp(), "record_transport")) as { recording: { trackIds: string[] } };
      expect(started.recording.trackIds).toEqual([track.id]);
      // Play only once the take runs (Tracktion starts recording on the engine's next message-loop turn).
      const running = Date.now() + 10_000;
      let currentBeat = 0;
      while (currentBeat < 0.5 && Date.now() < running) {
        await new Promise((resolve) => setTimeout(resolve, 50));
        currentBeat =
          ((await call(mcp(), "get_transport")) as { recording: { currentBeat?: number } }).recording.currentBeat ?? 0;
      }
      expect(currentBeat).toBeGreaterThanOrEqual(0.5);
      await engineClient.request("test.injectMidi", {
        events: [
          { sampleTime: 0, bytes: [0x90, 60, 90] },
          { sampleTime: 4800, bytes: [0x80, 60, 0] },
        ],
        relative: true,
      });
      const deadline = Date.now() + 10_000;
      while (!(notesSoFar.length === 1 && notesSoFar[0]?.held === false) && Date.now() < deadline)
        await new Promise((resolve) => setTimeout(resolve, 50));
      expect(notesSoFar).toEqual([expect.objectContaining({ pitch: 60, velocity: 90, held: false })]);
    } finally {
      engineClient.close();
    }

    await call(mcp(), "stop_transport");
    const { tracks } = (await call(mcp(), "get_project")) as { tracks: ClipTrack[] };
    const clips = tracks.find((t) => t.id === track.id)?.clips ?? [];
    expect(clips).toHaveLength(1);
    expect(clips[0]).toMatchObject({ kind: "midi", noteCount: 1 });
    const { notes } = (await call(mcp(), "list_notes", { clipId: clips[0]?.id })) as {
      notes: { pitch: number; velocity: number; length: number }[];
    };
    expect(notes).toHaveLength(1);
    expect(notes[0]).toMatchObject({ pitch: 60, velocity: 90 });
    expect(notes[0]?.length).toBeCloseTo(0.2, 2); // 4800 samples at 48 kHz = 0.1 s = 0.2 beats at 120 BPM
    expect(await call(mcp(), "undo_edit")).toEqual({ applied: true, description: "transport.record" });
    const after = (await call(mcp(), "get_project")) as { tracks: ClipTrack[] };
    expect(after.tracks.find((t) => t.id === track.id)?.clips).toEqual([]);
  });

  it("T-070 list_midi_inputs and set_midi_input_enabled toggle the virtual test MIDI input", async () => {
    type Input = { id: string; name: string; enabled: boolean; controller: boolean };
    let input: Input | undefined;
    const deadline = Date.now() + 10_000; // Tracktion builds its MIDI device list asynchronously at start-up
    while (!input && Date.now() < deadline) {
      const { inputs } = (await call(mcp(), "list_midi_inputs")) as { inputs: Input[] };
      input = inputs.find((i) => i.name === "Vibe Test MIDI In");
      if (!input) await new Promise((resolve) => setTimeout(resolve, 100));
    }
    expect(input?.enabled).toBe(true);
    const id = input?.id ?? "";

    expect(await call(mcp(), "set_midi_input_enabled", { id, enabled: false })).toEqual({ ...input, enabled: false });
    const { inputs } = (await call(mcp(), "list_midi_inputs")) as { inputs: Input[] };
    expect(inputs.find((i) => i.id === id)?.enabled).toBe(false);
    await call(mcp(), "set_midi_input_enabled", { id, enabled: true });

    // T-190: the same port as a controller and back.
    expect(await call(mcp(), "set_midi_input_controller", { id, controller: true })).toEqual({
      ...input,
      enabled: false,
      controller: true,
    });
    expect(await call(mcp(), "set_midi_input_controller", { id, controller: false })).toEqual(input);

    const unknown = (await mcp().client.callTool({
      name: "set_midi_input_enabled",
      arguments: { id: "no-such-input", enabled: true },
    })) as CallToolResult;
    expect(unknown.isError).toBe(true);
    expect((JSON.parse(textOf(unknown)) as { error: { code: string } }).error.code).toBe("invalid_params");
  });
});
