// T-208: what the MCP server leaves out of results, and what it never leaves out (fake engine).
import { commandRegistry, type CommandInfo, type JsonSchema } from "@vibe-daw/schema";
import type { CallToolResult } from "@modelcontextprotocol/sdk/types.js";
import { describe, expect, it } from "vitest";
import { describe as describeTool } from "../src/describeTool.js";
import { EngineRpcError } from "../src/engineClient.js";
import { callTool, type CommandTransport } from "../src/server.js";
import { COMMANDS_WITHOUT_CLIPS, idsResult, shortResult } from "../src/shortResults.js";
import { buildTools } from "../src/tools.js";

const tools = buildTools();
const commands: CommandInfo[] = Object.values(commandRegistry);
const batchable = commands.filter((info) => info.undoable && info.name !== "edit.batch");

function toolNamed(name: string): (typeof tools)[number] {
  const tool = tools.find((candidate) => candidate.name === name);
  if (!tool) throw new Error(`no tool ${name}`);
  return tool;
}

/** An engine that answers every request with `result` (or throws it) and records the requests. */
function fakeEngine(result: unknown): { engine: CommandTransport; requests: { method: string; params: unknown }[] } {
  const requests: { method: string; params: unknown }[] = [];
  const request = (method: string, params: unknown): Promise<unknown> => {
    requests.push({ method, params });
    return result instanceof Error ? Promise.reject(result) : Promise.resolve(result);
  };
  return { engine: { request }, requests };
}

function parsed(result: CallToolResult): unknown {
  const [first] = result.content;
  if (first?.type !== "text") throw new Error("expected text");
  return JSON.parse(first.text);
}

const run = async (engine: CommandTransport, name: string, args: Record<string, unknown> = {}): Promise<unknown> =>
  parsed(await callTool(engine, toolNamed(name), args));

/** A value that matches a result schema, with two items per list and a different text for every string. */
function sample(schema: JsonSchema): unknown {
  let next = 1;
  const value = (node: JsonSchema): unknown => {
    if (node["type"] === "array") return [value(node["items"] as JsonSchema), value(node["items"] as JsonSchema)];
    if (node["type"] === "object") {
      const properties = (node["properties"] ?? {}) as Record<string, JsonSchema>;
      return Object.fromEntries(Object.entries(properties).map(([key, child]) => [key, value(child)]));
    }
    if (node["type"] === "string") return `text-${next++}`;
    return node["type"] === "boolean" ? true : next++;
  };
  return value(schema);
}

const track = (id: string, clipIds: string[], more: Record<string, unknown> = {}): Record<string, unknown> => ({
  id,
  name: `Track ${id}`,
  clips: clipIds.map((clipId) => ({ id: clipId, trackId: id })),
  devices: [{ id: `${id}-synth`, pluginId: "synth" }],
  ...more,
});
const project = {
  tempoBpm: 120,
  tracks: [track("t1", ["c1", "c2"]), track("t2", []), track("t3", ["c3"], { parentId: "t2" })],
  master: { id: "master", devices: [] },
  dirty: true,
};

describe("T-208 tools that change tracks", () => {
  it("T-208 AC1 every command that returns tracks is short, except where its clips are new or were asked for", () => {
    const returnsTracks = commands
      .filter((info) => info.mcp && JSON.stringify(info.resultSchema).includes('"title":"Track"'))
      .map((info) => info.name)
      .filter((name) => !COMMANDS_WITHOUT_CLIPS.has(name));
    expect(returnsTracks.sort()).toEqual([
      "project.get",
      "project.new",
      "project.open",
      "recovery.restore",
      "track.duplicate",
      "track.list",
      "version.setAB",
      "version.switch",
      "version.toggleAB",
    ]);
    for (const name of COMMANDS_WITHOUT_CLIPS) {
      const info = commandRegistry[name as keyof typeof commandRegistry];
      expect(JSON.stringify(info.resultSchema), name).toContain('"title":"Track"');
      expect(JSON.stringify(shortResult(name, sample(info.resultSchema))), name).not.toContain('"clips"');
    }
  });

  it("T-208 AC1 a changed track has clipCount instead of clips and everything else", async () => {
    const { clips, ...rest } = track("t1", ["c1", "c2"]);
    expect(clips).toHaveLength(2);
    const { engine } = fakeEngine({ track: track("t1", ["c1", "c2"]) });
    const result = await callTool(engine, toolNamed("set_volume_mixer"), { trackId: "t1", volumeDb: -6 });
    expect(parsed(result)).toEqual({ track: { ...rest, clipCount: 2 } });
    expect(result.structuredContent).toEqual(parsed(result));
    const moved = await run(fakeEngine({ tracks: project.tracks }).engine, "move_track");
    expect((moved as { tracks: { clipCount: number }[] }).tracks.map(({ clipCount }) => clipCount)).toEqual([2, 0, 1]);
    const master = { master: { id: "master", volumeDb: -3 } };
    expect(await run(fakeEngine(master).engine, "set_volume_mixer")).toEqual(master);
  });

  it("T-208 AC1 duplicate_track keeps the clips, their ids are new", async () => {
    const result = { tracks: [track("t4", ["c8", "c9"])] };
    expect(await run(fakeEngine(result).engine, "duplicate_track", { trackIds: ["t1"] })).toEqual(result);
  });

  it("T-208 AC1 the description and describe_tool say what is left out and how to get it", () => {
    for (const { command, description } of tools.filter((tool) => COMMANDS_WITHOUT_CLIPS.has(tool.command))) {
      expect(description, command).toMatch(/Returns \{.*TrackWithoutClips/);
      expect(description, command).toContain("clipCount instead of clips: list_tracks {trackIds} returns the clips.");
    }
    const described = parsed(describeTool(tools, { tool: "set_volume_mixer" })) as Record<string, object>;
    expect(JSON.stringify(described["outputSchema"])).toContain('"#/types/TrackWithoutClips"');
    const type = parsed(describeTool(tools, { type: "TrackWithoutClips" })) as Record<
      string,
      { properties: object; required: string[] }
    >;
    expect(type["TrackWithoutClips"]?.properties).toHaveProperty("clipCount");
    expect(type["TrackWithoutClips"]?.properties).not.toHaveProperty("clips");
    expect(type["TrackWithoutClips"]?.required).toContain("clipCount");
    expect(type["TrackWithoutClips"]?.required).not.toContain("clips");
  });

  it("T-208 results and errors are JSON without indentation", async () => {
    const error = new EngineRpcError(-32001, "no such track", { code: "track_not_found", trackId: "x" });
    for (const outcome of [{ track: track("t1", ["c1"]) }, error]) {
      const { content } = await callTool(fakeEngine(outcome).engine, toolNamed("rename_track"), {});
      const text = content[0]?.type === "text" ? content[0].text : "";
      expect(text).toBe(JSON.stringify(JSON.parse(text)));
    }
  });
});

describe("T-208 get_project and list_tracks", () => {
  it("T-208 AC2 describe_tool shows both forms of a track", () => {
    for (const tool of ["get_project", "list_tracks"]) {
      const described = parsed(describeTool(tools, { tool })) as {
        outputSchema: { properties: { tracks: { items: unknown } } };
        types: object;
      };
      expect(described.outputSchema.properties.tracks.items, tool).toEqual({
        anyOf: [{ $ref: "#/types/Track" }, { $ref: "#/types/TrackWithoutClips" }],
      });
      expect(Object.keys(described.types), tool).toEqual(expect.arrayContaining(["Track", "TrackWithoutClips"]));
    }
    // Other tools return a complete project.
    expect(JSON.stringify(parsed(describeTool(tools, { type: "Project" })))).not.toContain("TrackWithoutClips");
    expect(JSON.stringify(parsed(describeTool(tools, { tool: "open_project" })))).not.toContain("TrackWithoutClips");
  });

  it("T-208 AC2 the default result is the engine's, and the engine gets no unknown arguments", async () => {
    for (const args of [{}, { clips: true }, { trackIds: null, clips: null }]) {
      const { engine, requests } = fakeEngine(project);
      expect(await run(engine, "get_project", args)).toEqual(project);
      expect(await run(engine, "list_tracks", args)).toEqual(project);
      expect(requests).toEqual([
        { method: "project.get", params: {} },
        { method: "track.list", params: {} },
      ]);
    }
  });

  it("T-208 AC2 trackIds and clips return exactly the asked parts", async () => {
    const { engine, requests } = fakeEngine(project);
    const [first, second, third] = project.tracks;
    // In arrangement order, and a group without its tracks.
    expect(await run(engine, "get_project", { trackIds: ["t3", "t1"] })).toEqual({
      ...project,
      tracks: [first, third],
    });
    expect(await run(engine, "list_tracks", { trackIds: ["t2"] })).toEqual({ ...project, tracks: [second] });
    const short = ({ clips, ...rest }: Record<string, unknown>): object => ({
      ...rest,
      clipCount: (clips as unknown[]).length,
    });
    expect(await run(engine, "get_project", { clips: false })).toEqual({
      ...project,
      tracks: project.tracks.map(short),
    });
    expect(await run(engine, "list_tracks", { clips: false, trackIds: ["t1"] })).toEqual({
      ...project,
      tracks: [short(first ?? {})],
    });
    expect(requests.every(({ params }) => JSON.stringify(params) === "{}")).toBe(true);
  });

  it("T-208 AC2 a wrong filter is an error, not a shorter answer", async () => {
    const { engine } = fakeEngine(project);
    for (const name of ["get_project", "list_tracks"]) {
      expect(await run(engine, name, { trackIds: ["t1", "nope"] })).toMatchObject({
        error: { code: "track_not_found", data: { trackId: "nope" } },
      });
      for (const trackIds of [[], "t1", [1]]) {
        expect(await run(engine, name, { trackIds })).toMatchObject({
          error: { code: "invalid_params", data: { path: "params.trackIds" } },
        });
      }
      expect(await run(engine, name, { clips: "no" })).toMatchObject({
        error: { code: "invalid_params", data: { path: "params.clips" } },
      });
    }
    expect(JSON.stringify(await run(engine, "get_project", { trackIds: ["master"] }))).toContain(
      "master is not in tracks",
    );
  });
});

describe('T-208 results: "ids"', () => {
  it("T-208 AC1 no command loses an id of what it creates, changes or removes", () => {
    for (const { name, resultSchema } of batchable) {
      const full = sample(resultSchema) as Record<string, unknown>;
      const ids = idsResult(name, full) as Record<string, unknown>;
      for (const [key, value] of Object.entries(full)) {
        const where = `${name} ${key}`;
        if (/Ids?$/.test(key)) expect(ids[key], where).toEqual(value);
        else if (typeof value === "object" && !Array.isArray(value) && value !== null && "id" in value)
          expect(ids[key], where).toMatchObject({ id: value.id });
      }
    }
  });

  it("T-208 AC1 the lists left out are known: none of them has new objects", () => {
    const leftOut = batchable.flatMap(({ name, resultSchema }) => {
      const full = sample(resultSchema) as Record<string, unknown>;
      const ids = idsResult(name, full) as Record<string, unknown>;
      return Object.entries(full)
        .filter(([key, value]) => Array.isArray(value) && !(key in ids))
        .map(([key]) => `${name} ${key}`);
    });
    expect(leftOut.sort()).toEqual([
      "key.remove keyChanges",
      "mixer.adjust levels",
      "notes.humanize notes",
      "notes.quantize notes",
      "notes.transpose notes",
      "notes.update notes",
      "track.group tracks",
      "track.move tracks",
      "track.ungroup tracks",
    ]);
  });

  it("T-208 AC1 the ids of new objects are complete, also inside duplicated tracks", () => {
    expect(idsResult("track.duplicate", { tracks: [track("t4", ["c8", "c9"])] })).toEqual({
      tracks: [
        {
          id: "t4",
          clips: [
            { id: "c8", trackId: "t4" },
            { id: "c9", trackId: "t4" },
          ],
          devices: [{ id: "t4-synth" }],
        },
      ],
    });
    expect(idsResult("track.group", { group: track("g", []), tracks: project.tracks })).toEqual({ group: { id: "g" } });
    expect(idsResult("notes.add", { noteIds: ["1", "2"] })).toEqual({ noteIds: ["1", "2"] });
    expect(idsResult("sampler.addKit", { sounds: [{ id: "s1", name: "Kick" }, { id: "s2" }] })).toEqual({
      sounds: [{ id: "s1" }, { id: "s2" }],
    });
    expect(idsResult("clip.split", { first: { id: "c1", start: 0 }, second: { id: "c2", start: 4 } })).toEqual({
      first: { id: "c1" },
      second: { id: "c2" },
    });
    expect(idsResult("transport.setTempo", { tempoBpm: 100, playing: false })).toEqual({});
  });
});
