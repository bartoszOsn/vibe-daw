// T-208: batch_edit takes tool names and command names and can return only ids (fake engine).
import { commandRegistry } from "@vibe-daw/schema";
import type { CallToolResult } from "@modelcontextprotocol/sdk/types.js";
import { describe, expect, it } from "vitest";
import { describe as describeTool } from "../src/describeTool.js";
import { EngineRpcError } from "../src/engineClient.js";
import { callTool, type CommandTransport } from "../src/server.js";
import { buildTools, toolNameForCommand } from "../src/tools.js";

const tools = buildTools();
const batchTool = tools.find((tool) => tool.name === "batch_edit");
if (!batchTool) throw new Error("no batch_edit");
const { description } = batchTool;

interface Outcome {
  requests: { method: string; params: Record<string, unknown> }[];
  result: CallToolResult;
  value: Record<string, unknown>;
}

async function batch(args: Record<string, unknown>, answer: unknown = { results: [] }): Promise<Outcome> {
  const requests: Outcome["requests"] = [];
  const engine: CommandTransport = {
    request: (method, params) => {
      requests.push({ method, params: params as Record<string, unknown> });
      return answer instanceof Error ? Promise.reject(answer) : Promise.resolve(answer);
    },
  };
  const result = await callTool(engine, batchTool as NonNullable<typeof batchTool>, args);
  const [first] = result.content;
  if (first?.type !== "text") throw new Error("expected text");
  return { requests, result, value: JSON.parse(first.text) as Record<string, unknown> };
}

describe("T-208 batch_edit names", () => {
  it("T-208 every undoable tool works by tool name and by command name", async () => {
    const batchable = tools.filter((tool) => tool.undoable && tool.name !== "batch_edit");
    expect(batchable.length).toBeGreaterThan(40);
    const expected = batchable.map((tool) => ({ method: tool.command, params: { a: 1 } }));
    for (const key of ["name", "command"] as const) {
      const commands = batchable.map((tool) => ({ method: tool[key], params: { a: 1 } }));
      const { requests } = await batch({ label: "All", commands });
      expect(requests).toEqual([{ method: "edit.batch", params: { label: "All", commands: expected } }]);
    }
  });

  it("T-208 the arguments of an entry are converted as for a single call", async () => {
    const args = { trackId: "t1", index: null, parentId: null };
    const single: unknown[] = [];
    const engine: CommandTransport = {
      request: (_method, params) => {
        single.push(params);
        return Promise.resolve({});
      },
    };
    const move = tools.find((tool) => tool.name === "move_track");
    if (!move) throw new Error("no move_track");
    await callTool(engine, move, args);
    // parentId: null means "in no group" and stays; any other null is an absent argument.
    expect(single).toEqual([{ trackId: "t1", parentId: null }]);
    const { requests } = await batch({ commands: [{ method: "move_track", params: args }] });
    expect(requests[0]?.params["commands"]).toEqual([{ method: "track.move", params: single[0] }]);
  });

  it("T-208 an unknown name is refused with its position and similar tools, before anything runs", async () => {
    for (const [method, similar] of [
      ["set_volume", "set_volume_mixer"],
      ["mixer.volume", "set_volume_mixer"],
      ["add_track", "create_track"],
      ["track.add", "create_track"],
      ["delete_send", "remove_send"],
      ["mcp__vibe-daw__move_clip", "move_clip"],
      ["quantise_notes", "quantize_notes"],
      // T-209, findings 5 and 6 of the second review of T-208
      ["set_track_volume", "set_volume_mixer"],
      ["track.setVolume", "set_volume_mixer"],
      ["set_track_pan", "set_pan_mixer"],
      ["create_group", "group_track"],
      ["new_group", "group_track"],
      ["add_audio_clip", "import_audio_clip"],
      ["rename_clip", "update_clip"],
      ["mute_clip", "update_clip"],
      ["unmute_track", "set_mute_track"],
      ["solo_track", "set_solo_track"],
      ["set_tempo", "set_tempo_transport"],
      ["delete_note", "remove_notes"],
      ["set_clip_gain", "set_gain_clip"],
      ["add_effect", "add_effect_device"],
      ["add_marker", "set_warp_markers_clip"], // T-134: no tool had to do with markers before
    ] as const) {
      const { requests, result, value } = await batch({ commands: [{ method: "move_clip" }, { method }] });
      expect(requests).toEqual([]);
      expect(result.isError).toBe(true);
      expect(value["error"]).toMatchObject({
        code: "unknown_command",
        data: { index: 1, method, path: "params.commands[1].method" },
      });
      const { message } = value["error"] as { message: string };
      const [, first] = message.split(`params.commands[1].method: unknown tool or command "${method}"; did you mean `);
      expect(first?.split(/ or |\?/)[0], message).toBe(similar);
    }
    // Only the verb matches, or a word that half of the tools have: no suggestion is better than a wrong one (T-209).
    for (const method of ["xyz", "add_scene", "delete_version", "duplicate_region", "track", "clip.freeze"]) {
      const { value } = await batch({ commands: [{ method }] });
      expect(JSON.stringify(value), method).toContain("write the name of an undoable tool");
      expect(JSON.stringify(value), method).not.toContain("did you mean");
    }
  });

  it("T-208 what the engine checks goes to the engine: wrong shapes, gestures and tools that only read", async () => {
    const commands = [{ method: "list_notes" }, { params: {} }, "x", { method: "clip.move", params: 3 }];
    const { requests } = await batch({ commands });
    expect(requests[0]?.params["commands"]).toEqual([{ method: "notes.list" }, ...commands.slice(1)]);
    const gesture = { method: "mixer.setVolume", params: { gesture: { id: "g", phase: "begin" } } };
    expect((await batch({ commands: [gesture] })).requests[0]?.params["commands"]).toEqual([gesture]);
    expect((await batch({ commands: "x" })).requests[0]?.params).toEqual({ commands: "x" });
  });

  it("T-208 tools that cannot be batched go to the engine as they are, which refuses them with their index", async () => {
    // Converting them here would fail with a path (and an index) inside the entry, or with none.
    for (const [method, command, params] of [
      ["batch_edit", "edit.batch", { commands: [{ method: "bogus" }] }],
      ["edit.batch", "edit.batch", { commands: [{ method: "move_clip" }], results: "short" }],
      ["get_project", "project.get", { trackIds: [] }],
      ["list_tracks", "track.list", { clips: "no" }],
      ["analyze_audio", "analysis.analyze", { spectrogram: null }],
    ] as const) {
      const { requests } = await batch({ commands: [{ method: "move_clip" }, { method, params }] });
      expect(requests[0]?.params["commands"], method).toEqual([{ method: "clip.move" }, { method: command, params }]);
    }
  });

  it("T-209 the description says what other calls do during a batch (T-207, T-213)", () => {
    expect(description).toContain("stop_transport and pause_transport act at once");
    expect(description).toContain("a take is in the project only after the batch");
    expect(description).toContain("Your other calls, also reads, wait for its end");
  });

  it("T-208 the description lists what is allowed, as the registry has it, and says that gesture is not", () => {
    const allowed = /Allowed are the undoable tools: (.*?)\. Everything else/.exec(description)?.[1] ?? "";
    const groups = ["automation", "clip", "notes", "device", "mixer", "sampler", "send", "track"];
    for (const group of groups) expect(allowed).toContain(group);
    for (const info of Object.values(commandRegistry)) {
      if (!info.mcp || info.name === "edit.batch") continue;
      const named = allowed.includes(toolNameForCommand(info.name));
      const inGroup = groups.includes(info.name.split(".")[0] ?? "");
      if (info.undoable) expect(named, info.name).toBe(!inGroup);
      // Plain reads are excluded in general; those that only look like changes are named.
      else if (inGroup && info.mutates) expect(named, info.name).toBe(true);
      else if (!inGroup) expect(named, info.name).toBe(false);
    }
    expect(commandRegistry["edit.batch"].description).toContain("At most 256 commands");
    expect(description).toContain("At most 256 commands");
    const entry = describeTool(tools, { type: "BatchCommand" }).content[0];
    for (const text of [JSON.stringify(batchTool.inputSchema), entry?.type === "text" ? entry.text : ""]) {
      expect(text).toContain("Tool name (move_clip) or command name");
      expect(text).toContain("without gesture");
      expect(text).not.toContain("not the tool name");
    }
  });
});

describe("T-212 batch_edit references", () => {
  it("T-212 the texts explain a reference, and it reaches the engine unchanged", async () => {
    expect(description).toContain('{"$result": 0, "path": "clip.id"}');
    expect(description).toContain("describe_tool shows the result fields of each tool");
    expect(JSON.stringify(batchTool.inputSchema)).toContain("$result");
    const params = { trackId: { $result: 0, path: "track.id" }, index: null };
    const { requests } = await batch({ commands: [{ method: "create_track" }, { method: "move_track", params }] });
    expect(requests[0]?.params["commands"]).toEqual([
      { method: "track.create" },
      { method: "track.move", params: { trackId: params.trackId } },
    ]);
  });
});

describe("T-208 batch_edit results", () => {
  const track = { id: "t1", name: "Bass", clips: [{ id: "c1" }], devices: [{ id: "d1" }] };
  const commands = [
    { method: "set_volume_mixer", params: {} },
    { method: "track.duplicate", params: {} },
    { method: "add_notes", params: {} },
  ];
  const answer = { results: [{ track }, { tracks: [track] }, { noteIds: ["1"] }] };

  it('T-208 AC1 "full" is the default and returns what each tool returns by itself', async () => {
    const { clips, ...rest } = track;
    const expected = { results: [{ track: { ...rest, clipCount: clips.length } }, ...answer.results.slice(1)] };
    for (const args of [{ commands }, { commands, results: "full" }, { commands, results: null }]) {
      const { requests, result, value } = await batch(args, answer);
      expect(value).toEqual(expected);
      expect(result.structuredContent).toEqual(expected);
      expect(requests[0]?.params).not.toHaveProperty("results");
    }
  });

  it('T-208 AC1 "ids" returns the ids per command', async () => {
    const { requests, value } = await batch({ commands, results: "ids" }, answer);
    expect(value).toEqual({
      results: [
        { track: { id: "t1" } },
        { tracks: [{ id: "t1", clips: [{ id: "c1" }], devices: [{ id: "d1" }] }] },
        { noteIds: ["1"] },
      ],
    });
    expect(requests[0]?.params).not.toHaveProperty("results");
  });

  it('T-208 the texts say what "ids" leaves out and when "full" is large', () => {
    expect(description).toContain("values the engine limited or rounded are not reported");
    // Each result of these tools lists all tracks, because their order is the result.
    const listsAllTracks = /"full" can be very large for (.*?), which return all tracks each time/.exec(description);
    expect(listsAllTracks?.[1]?.split(/, | and /).sort()).toEqual(["group_track", "move_track", "ungroup_track"]);
    const described = describeTool(tools, { tool: "batch_edit" }).content[0];
    const { outputSchema } = JSON.parse(described?.type === "text" ? described.text : "") as { outputSchema: unknown };
    expect(JSON.stringify(outputSchema)).toContain('With results \\"ids\\" only its ids');
  });

  it("T-208 an error is the same in both modes, and an unknown mode is refused", async () => {
    const data = { code: "track_not_found", index: 1, method: "track.duplicate", trackId: "nope" };
    const error = new EngineRpcError(-32001, "commands[1] (track.duplicate): no such track", data);
    for (const results of ["full", "ids"]) {
      const { result, value } = await batch({ commands, results }, error);
      expect(result.isError).toBe(true);
      expect(value).toEqual({ error: { code: "track_not_found", message: error.message, data } });
    }
    const { requests, value } = await batch({ commands, results: "short" });
    expect(requests).toEqual([]);
    expect(value).toMatchObject({ error: { code: "invalid_params", data: { path: "params.results" } } });
  });
});
