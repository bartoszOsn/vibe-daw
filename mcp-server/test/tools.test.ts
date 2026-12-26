// Unit tests of the command -> MCP tool mapping (no engine needed).
import { commandRegistry, type CommandInfo } from "@vibe-daw/schema";
import { describe, expect, it } from "vitest";
import { buildTools, resultSummary, schemaWithToolNames, toolNameForCommand, withToolNames } from "../src/tools.js";

describe("tool name mapping", () => {
  it("maps <noun>.<verb> to <verb>_<noun> (snake_case, list pluralizes)", () => {
    expect(toolNameForCommand("project.get")).toBe("get_project");
    expect(toolNameForCommand("track.create")).toBe("create_track");
    expect(toolNameForCommand("track.list")).toBe("list_tracks");
    expect(toolNameForCommand("edit.undo")).toBe("undo_edit");
    expect(toolNameForCommand("clip.createMidi")).toBe("create_midi_clip");
    expect(toolNameForCommand("mixerChannel.list")).toBe("list_mixer_channels");
    expect(toolNameForCommand("analysis.list")).toBe("list_analysis");
    expect(toolNameForCommand("project.render")).toBe("render_project"); // T-089
    expect(toolNameForCommand("track.group")).toBe("group_track"); // T-122
    expect(toolNameForCommand("track.ungroup")).toBe("ungroup_track");
    expect(toolNameForCommand("export.audio")).toBe("export_audio"); // T-083 (override)
    expect(toolNameForCommand("recovery.list")).toBe("list_recoveries"); // T-086 (override)
    expect(toolNameForCommand("audio.getDevices")).toBe("get_audio_devices"); // T-070 (override)
    expect(toolNameForCommand("audio.setDevice")).toBe("set_audio_device"); // T-070 (override)
    expect(toolNameForCommand("midi.listInputs")).toBe("list_midi_inputs"); // T-070 (override)
    expect(toolNameForCommand("samples.getFolders")).toBe("get_sample_folders"); // T-148 (override)
    expect(toolNameForCommand("sampler.addSound")).toBe("add_sampler_sound"); // T-147 (override)
    expect(toolNameForCommand("samples.addFolder")).toBe("add_sample_folder"); // T-148 (override)
    expect(toolNameForCommand("samples.removeFolder")).toBe("remove_sample_folder"); // T-148 (override)
    expect(toolNameForCommand("samples.listSubfolders")).toBe("list_sample_subfolders"); // T-148 (override)
    expect(toolNameForCommand("analysis.analyzeFile")).toBe("analyze_file"); // T-149 (override)
    expect(toolNameForCommand("samples.startPreview")).toBe("start_sample_preview"); // T-149 (override)
    expect(toolNameForCommand("samples.stopPreview")).toBe("stop_sample_preview"); // T-149 (override)
    expect(toolNameForCommand("samples.getPreview")).toBe("get_sample_preview"); // T-149 (override)
    expect(toolNameForCommand("samples.setPreviewVolume")).toBe("set_sample_preview_volume"); // T-149 (override)
    expect(toolNameForCommand("samples.getPeaks")).toBe("get_sample_peaks"); // T-149 (override)
    expect(toolNameForCommand("samples.search")).toBe("search_samples"); // T-148
    expect(toolNameForCommand("samples.rescan")).toBe("rescan_samples"); // T-148
    expect(toolNameForCommand("midi.setInputController")).toBe("set_midi_input_controller"); // T-190 (override)
    expect(toolNameForCommand("midi.setInputEnabled")).toBe("set_midi_input_enabled"); // T-070 (override)
  });

  it("rejects command names that are not <noun>.<verb>", () => {
    expect(() => toolNameForCommand("project")).toThrow(/<noun>.<verb>/);
    expect(() => toolNameForCommand("a.b.c")).toThrow(/<noun>.<verb>/);
    expect(() => toolNameForCommand("track.")).toThrow(/<noun>.<verb>/);
  });

  it("T-192 AC2 writes tool names for command names in texts, but not for quoted values and other dotted names", () => {
    expect(withToolNames("See notes.list, `analysis.audition` (analysis.analyze-style), or edit.undo.")).toBe(
      "See list_notes, `audition_plugin` (analyze_audio-style), or undo_edit.",
    );
    const unchanged = 'method "clip.move"; clip.loop.offset, clip.update.x, data.path, e.g. main.js, live.watch';
    expect(withToolNames(unchanged)).toBe(unchanged);
    const schema = { description: "clip.move", properties: { description: { default: "clip.move" } } };
    expect(schemaWithToolNames(schema)).toEqual({ ...schema, description: "move_clip" });
  });

  it("exposes the T-040 device chain commands as tools", () => {
    const names = buildTools().map((t) => t.name);
    expect(names).toEqual(
      expect.arrayContaining([
        "add_instrument_device",
        "add_effect_device",
        "remove_device",
        "move_device",
        "set_bypass_device",
      ]),
    );
  });

  it("exposes the T-041 device parameter commands as tools", () => {
    const names = buildTools().map((t) => t.name);
    expect(names).toEqual(
      expect.arrayContaining(["list_parameters_device", "get_parameter_device", "set_parameter_device"]),
    );
    // set_parameter_device takes the same names as the reported DeviceParameter: value (plain), normalized and text.
    const setTool = buildTools().find((t) => t.name === "set_parameter_device");
    const properties = setTool?.inputSchema.properties as Record<string, { description: string } | undefined>;
    expect(properties.value?.description).toContain("DeviceParameter.value");
    expect(properties.normalized?.description).toContain("DeviceParameter.normalized");
    // T-126: and text, a choice or a number with a unit.
    expect(properties.text?.description).toContain("DeviceParameter.choices");
    expect(setTool?.description).toContain("exactly one way");
  });

  it("exposes the T-048 send commands as tools", () => {
    const names = buildTools().map((t) => t.name);
    expect(names).toEqual(expect.arrayContaining(["add_send", "set_level_send", "remove_send"]));
  });

  it("exposes the T-042 device preset commands as tools", () => {
    const names = buildTools().map((t) => t.name);
    expect(names).toEqual(expect.arrayContaining(["list_presets_device", "load_preset_device"]));
  });

  it("exposes the T-045 sampler commands as tools", () => {
    const names = buildTools().map((t) => t.name);
    expect(names).toEqual(expect.arrayContaining(["set_sounds_sampler", "get_sounds_sampler"]));
  });

  it("T-072 exposes transport.setMetronome as set_metronome_transport, not read-only", () => {
    const tool = buildTools().find((t) => t.name === "set_metronome_transport");
    expect(tool?.command).toBe("transport.setMetronome");
    expect(tool?.annotations.readOnlyHint).toBe(false);
    expect(buildTools(undefined, { readOnly: true }).map((t) => t.name)).not.toContain("set_metronome_transport");
  });

  it("T-189 exposes transport.pause as pause_transport, not read-only", () => {
    const tool = buildTools().find((t) => t.name === "pause_transport");
    expect(tool?.command).toBe("transport.pause");
    expect(tool?.description).toContain("stays where playback stopped");
    expect(buildTools(undefined, { readOnly: true }).map((t) => t.name)).not.toContain("pause_transport");
  });

  it("T-073 exposes transport.record as record_transport, not read-only", () => {
    const tool = buildTools().find((t) => t.name === "record_transport");
    expect(tool?.command).toBe("transport.record");
    expect(tool?.annotations.readOnlyHint).toBe(false);
    expect(buildTools(undefined, { readOnly: true }).map((t) => t.name)).not.toContain("record_transport");
  });

  it("T-071 exposes the track input, monitor and arm commands as tools that are not read-only", () => {
    for (const [name, command] of [
      ["set_input_track", "track.setInput"],
      ["set_monitor_track", "track.setMonitor"],
      ["set_armed_track", "track.setArmed"],
    ] as const) {
      const tool = buildTools().find((t) => t.name === name);
      expect(tool?.command, name).toBe(command);
      expect(tool?.annotations.readOnlyHint, name).toBe(false);
      expect(buildTools(undefined, { readOnly: true }).map((t) => t.name)).not.toContain(name);
    }
  });

  it("T-125 exposes the live note commands as tools that change nothing", () => {
    for (const [name, command] of [
      ["note_on_track", "track.noteOn"],
      ["note_off_track", "track.noteOff"],
      ["play_note_track", "track.playNote"],
    ] as const) {
      const tool = buildTools().find((t) => t.name === name);
      expect(tool?.command, name).toBe(command);
      expect(tool?.annotations.readOnlyHint, name).toBe(true);
    }
  });

  it("T-127 exposes the live data query as the read-only tool get_live_data, and not the stream", () => {
    const tools = buildTools(undefined, { readOnly: true });
    expect(tools.find((t) => t.name === "get_live_data")?.command).toBe("live.getData");
    expect(tools.map((t) => t.command)).not.toContain("live.watch");
  });

  it("exposes the T-063 analysis command as a read-only tool", () => {
    const tool = buildTools().find((t) => t.name === "analyze_audio");
    expect(tool?.command).toBe("analysis.analyze");
    expect(tool?.annotations.readOnlyHint).toBe(true);
    expect(buildTools(undefined, { readOnly: true }).map((t) => t.name)).toContain("analyze_audio");
  });

  it("T-150 exposes analysis.masking as the read-only tool detect_masking", () => {
    const tool = buildTools(undefined, { readOnly: true }).find((t) => t.name === "detect_masking");
    expect(tool?.command).toBe("analysis.masking");
    expect(tool?.annotations.readOnlyHint).toBe(true);
    expect(tool?.description).toContain("Returns {description, ");
  });

  it("T-065 exposes analysis.audition as the read-only tool audition_plugin (T-066 name)", () => {
    const tool = buildTools().find((t) => t.name === "audition_plugin");
    expect(tool?.command).toBe("analysis.audition");
    expect(tool?.annotations.readOnlyHint).toBe(true);
    expect(buildTools(undefined, { readOnly: true }).map((t) => t.name)).toContain("audition_plugin");
    const input = tool?.inputSchema as { properties: Record<string, unknown>; required?: string[] } | undefined;
    expect(input?.required).toEqual(["pluginId"]);
    expect(Object.keys(input?.properties ?? {})).toEqual(
      expect.arrayContaining(["pluginId", "presetId", "parameters", "phrase"]),
    );
  });

  it("T-064 analyze_audio returns a required plain-English description with its rules", () => {
    const tool = buildTools().find((t) => t.name === "analyze_audio");
    const output = tool?.outputSchema as
      | { properties: Record<string, { type?: string; description?: string } | undefined>; required: string[] }
      | undefined;
    expect(output?.required).toContain("description");
    expect(output?.properties.description?.type).toBe("string");
    expect(output?.properties.description?.description).toContain("very loud above -9 LUFS");
    expect(output?.properties.description?.description).toContain("Bass-heavy when bass is at least 6 dB above mid");
  });

  it("every command of the registry maps to a unique valid tool name", () => {
    const names = Object.keys(commandRegistry).map(toolNameForCommand);
    expect(new Set(names).size).toBe(names.length);
  });
});

describe("buildTools", () => {
  const info = (name: string, overrides: Partial<CommandInfo> = {}): CommandInfo =>
    ({
      ...commandRegistry["project.get"],
      name,
      ...overrides,
    }) as CommandInfo;

  it("skips commands with mcp: false", () => {
    const tools = buildTools([info("project.get"), info("track.list", { mcp: false })]);
    expect(tools.map((t) => t.name)).toEqual(["get_project"]);
  });

  it("detects tool name collisions", () => {
    expect(() => buildTools([info("track.list"), info("tracks.list")])).toThrow(/both map to the MCP tool name/);
  });

  it("requires object params schemas", () => {
    expect(() => buildTools([info("project.get", { paramsSchema: { type: "string" } })])).toThrow(/object schema/);
  });

  it("uses the command description and params schema; queries are read-only", () => {
    // Tools that differ from their command (T-066, T-208) have their own tests.
    const command = commandRegistry["transport.get"];
    const [getTransport] = buildTools([command]);
    expect(getTransport?.description).toBe(
      `${withToolNames(command.description)}\n\n${resultSummary(command.resultSchema)}`,
    );
    expect(getTransport?.inputSchema).toEqual(command.paramsSchema);
    expect(getTransport?.outputSchema).toEqual(command.resultSchema);
    expect(getTransport?.annotations.readOnlyHint).toBe(true);
    const [createTrack] = buildTools([commandRegistry["track.create"]]);
    expect(createTrack?.annotations.readOnlyHint).toBe(false);
  });
});
