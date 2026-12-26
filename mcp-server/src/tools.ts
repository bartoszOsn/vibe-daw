// MCP tool definitions generated at runtime from the command registry of @vibe-daw/schema.
//
// Every command with `mcp: true` becomes one tool. Tool name mapping (deterministic, see README):
//   "<noun>.<verb>" -> "<verb>_<noun>", both parts converted from camelCase to snake_case;
//   for the verb "list" the noun is pluralized ("track.list" -> "list_tracks").
// Examples: project.get -> get_project, track.create -> create_track, edit.undo -> undo_edit,
// clip.createMidi -> create_midi_clip.
// Exceptions (TOOL_NAME_OVERRIDES): the analysis tools (T-066), export.audio (T-083), the audio/MIDI device tools
// (T-070) and the sample folder tools (T-148), whose generated names read badly.
import { SPECTROGRAM_IMAGE_COMMANDS, SPECTROGRAM_IMAGE_NOTE, spectrogramImageInputSchema } from "./analysisTools.js";
import { BATCH_COMMAND, BATCH_DESCRIPTION, batchInputSchema } from "./batchEdit.js";
import { queuedResultSchema } from "./engineQueue.js";
import {
  COMMANDS_WITHOUT_CLIPS,
  shortResultSchema,
  TRACK_FILTER_COMMANDS,
  TRACK_FILTER_NOTE,
  trackFilterInputSchema,
  WITHOUT_CLIPS_NOTE,
} from "./shortResults.js";
import { commandRegistry, type CommandInfo, type JsonSchema } from "@vibe-daw/schema";

/** MCP tool names must match this (MCP spec / Claude API tool name rules). */
const TOOL_NAME_PATTERN = /^[a-z][a-z0-9_]{0,63}$/;

/** Tool names that do not follow the generated <verb>_<noun> rule (T-066). */
const TOOL_NAME_OVERRIDES: Readonly<Record<string, string>> = {
  "analysis.analyze": "analyze_audio", // generated: analyze_analysis
  "analysis.analyzeFile": "analyze_file", // generated: analyze_file_analysis (T-149)
  "analysis.audition": "audition_plugin", // generated: audition_analysis
  "analysis.detectTempo": "detect_tempo", // generated: detect_tempo_analysis (T-133)
  "analysis.masking": "detect_masking", // generated: masking_analysis (T-150)
  "export.audio": "export_audio", // generated: audio_export (T-083)
  "version.diff": "diff_versions", // generated: diff_version (T-081)
  "recovery.list": "list_recoveries", // generated: list_recoverys (T-086)
  "audio.getDevices": "get_audio_devices", // generated: get_devices_audio (T-070)
  "audio.setDevice": "set_audio_device", // generated: set_device_audio (T-070)
  "live.getData": "get_live_data", // generated: get_data_live (T-127)
  "midi.listInputs": "list_midi_inputs", // generated: list_inputs_midi (T-070)
  "samples.getFolders": "get_sample_folders", // generated: get_folders_samples (T-148)
  "samples.addFolder": "add_sample_folder", // generated: add_folder_samples (T-148)
  "samples.removeFolder": "remove_sample_folder", // generated: remove_folder_samples (T-148)
  "samples.listSubfolders": "list_sample_subfolders", // generated: list_subfolders_samples (T-148)
  "samples.startPreview": "start_sample_preview", // generated: start_preview_samples (T-149)
  "samples.stopPreview": "stop_sample_preview", // generated: stop_preview_samples (T-149)
  "samples.getPreview": "get_sample_preview", // generated: get_preview_samples (T-149)
  "samples.setPreviewVolume": "set_sample_preview_volume", // generated: set_preview_volume_samples (T-149)
  "samples.getPeaks": "get_sample_peaks", // generated: get_peaks_samples (T-149)
  "sampler.addSound": "add_sampler_sound", // generated: add_sound_sampler (T-147)
  "sampler.addKit": "add_sampler_kit", // generated: add_kit_sampler (T-147)
  "sampler.updateSound": "update_sampler_sound", // generated: update_sound_sampler (T-147)
  "sampler.removeSound": "remove_sampler_sound", // generated: remove_sound_sampler (T-147)
  "sampler.getPeaks": "get_sampler_peaks", // generated: get_peaks_sampler (T-147)
  "midi.setInputController": "set_midi_input_controller", // generated: set_input_controller_midi (T-190)
  "midi.setInputEnabled": "set_midi_input_enabled", // generated: set_input_enabled_midi (T-070)
};

export interface ToolDefinition {
  name: string;
  /** Engine command (JSON-RPC method) the tool calls. */
  command: string;
  description: string;
  inputSchema: JsonSchema & { type: "object" };
  /**
   * Present when the command result is a JSON object (MCP structuredContent must be an object). Not sent in tools/list
   * (T-192): it was 80 % of the list. The description ends with a one-line summary, describe_tool returns the rest.
   */
  outputSchema?: JsonSchema & { type: "object" };
  /** The command is an undo step; batch_edit takes only those (T-208). */
  undoable: boolean;
  /** readOnlyHint = the command is a query (`mutates: false`). */
  annotations: { readOnlyHint: boolean };
  /** T-066: the result is shaped as description text + stats text + spectrogram image (analysisTools.ts). */
  spectrogramImage?: boolean;
}

function snakeCase(identifier: string): string {
  return identifier.replace(/([a-z0-9])([A-Z])/g, "$1_$2").toLowerCase();
}

function plural(noun: string): string {
  return noun.endsWith("s") ? noun : `${noun}s`;
}

/** Maps a command name to its MCP tool name. Throws for names that are not "<noun>.<verb>". */
export function toolNameForCommand(command: string): string {
  const override = TOOL_NAME_OVERRIDES[command];
  if (override !== undefined) return override;
  const parts = command.split(".");
  if (parts.length !== 2 || !parts[0] || !parts[1]) {
    throw new Error(`command name "${command}" is not of the form <noun>.<verb>`);
  }
  const noun = snakeCase(parts[0]);
  const verb = snakeCase(parts[1]);
  const name = `${verb}_${verb === "list" ? plural(noun) : noun}`;
  if (!TOOL_NAME_PATTERN.test(name)) throw new Error(`tool name "${name}" (from ${command}) is not a valid tool name`);
  return name;
}

const TOOL_NAMES: ReadonlyMap<string, string> = new Map(
  Object.values(commandRegistry)
    .filter((info) => info.mcp)
    .map((info) => [info.name, toolNameForCommand(info.name)]),
);

/**
 * Text of the schema for an agent, which can only call tools: "see notes.list" becomes "see list_notes" (T-192). A name
 * in double quotes is a value (the method of a batch entry, the label of an undo step) and stays.
 */
export function withToolNames(text: string): string {
  return text.replace(/(?<![\w."])[a-z]\w*\.[a-z]\w*(?!\w|\.\w)/g, (name) => TOOL_NAMES.get(name) ?? name);
}

/** A copy of a JSON Schema with tool names in all its descriptions. */
export function schemaWithToolNames<T>(schema: T): T {
  const copy = (node: unknown): unknown => {
    if (Array.isArray(node)) return node.map(copy);
    if (typeof node !== "object" || node === null) return node;
    return Object.fromEntries(
      Object.entries(node).map(([key, value]) => [
        key,
        key === "description" && typeof value === "string" ? withToolNames(value) : copy(value),
      ]),
    );
  };
  return copy(schema) as T;
}

function isObjectSchema(schema: JsonSchema): schema is JsonSchema & { type: "object" } {
  return schema["type"] === "object";
}

interface SchemaNode {
  type?: unknown;
  title?: string;
  items?: SchemaNode;
  properties?: Record<string, SchemaNode>;
  required?: string[];
}

/** "Clip", "Note[]", "string[]", "{...}[]"; undefined for plain values, whose field name says enough. */
function typeLabel(node: SchemaNode): string | undefined {
  if (node.type === "array") {
    const { items = {} } = node;
    return `${typeLabel(items) ?? String(items.type)}[]`;
  }
  if (node.type !== "object") return undefined;
  return node.title ?? "{...}";
}

/** One line that says what a command returns, e.g. "Returns {device: Device, index}." ("?" = optional). */
export function resultSummary(resultSchema: JsonSchema): string {
  const { title, properties = {}, required = [] } = resultSchema as SchemaNode;
  const fields = Object.entries(properties).map(([name, node]) => {
    const label = typeLabel(node);
    return `${name}${required.includes(name) ? "" : "?"}${label === undefined ? "" : `: ${label}`}`;
  });
  return `Returns ${title === undefined ? "" : `${title} `}{${fields.join(", ")}}.`;
}

/** The description in the tool list: the command's, its result in one line, and a pointer to `details`. */
function toolDescription(info: CommandInfo, spectrogramImage: boolean): string {
  const description = info.name === BATCH_COMMAND ? BATCH_DESCRIPTION : info.description;
  const parts = [withToolNames(description) + (spectrogramImage ? SPECTROGRAM_IMAGE_NOTE : "")];
  if (isObjectSchema(info.resultSchema)) {
    // For get_project and list_tracks the line shows the default, a complete result.
    if (TRACK_FILTER_COMMANDS.has(info.name)) parts.push(`${resultSummary(info.resultSchema)} ${TRACK_FILTER_NOTE}`);
    else if (COMMANDS_WITHOUT_CLIPS.has(info.name))
      parts.push(`${resultSummary(shortResultSchema(info.name, info.resultSchema))} ${WITHOUT_CLIPS_NOTE}`);
    else parts.push(resultSummary(queuedResultSchema(info.name, info.resultSchema)));
  }
  if (info.details !== undefined) parts.push("Rare cases: describe_tool.");
  return parts.join("\n\n");
}

/** The input schema of a tool: the command's params, changed where the server's own arguments differ. */
function toolInputSchema(command: string, params: JsonSchema & { type: "object" }): JsonSchema & { type: "object" } {
  if (SPECTROGRAM_IMAGE_COMMANDS.has(command)) return spectrogramImageInputSchema(params);
  if (TRACK_FILTER_COMMANDS.has(command)) return trackFilterInputSchema(params);
  if (command === BATCH_COMMAND) return batchInputSchema(params);
  return params;
}

export interface BuildToolsOptions {
  /** T-024 `--read-only`: only commands with `mutates: false` become tools. */
  readOnly?: boolean;
}

/** Builds the tool list from command metadata; throws on non-object params or name collisions. */
export function buildTools(
  commands: readonly CommandInfo[] = Object.values(commandRegistry),
  options: BuildToolsOptions = {},
): ToolDefinition[] {
  const tools: ToolDefinition[] = [];
  const byName = new Map<string, string>();
  for (const info of commands) {
    if (!info.mcp) continue;
    if (options.readOnly === true && info.mutates) continue;
    const name = toolNameForCommand(info.name);
    const previous = byName.get(name);
    if (previous !== undefined) {
      throw new Error(`commands ${previous} and ${info.name} both map to the MCP tool name ${name}`);
    }
    byName.set(name, info.name);
    if (!isObjectSchema(info.paramsSchema)) {
      throw new Error(`params schema of ${info.name} must be an object schema to become an MCP tool`);
    }
    const spectrogramImage = SPECTROGRAM_IMAGE_COMMANDS.has(info.name);
    const tool: ToolDefinition = {
      name,
      command: info.name,
      description: toolDescription(info, spectrogramImage),
      inputSchema: schemaWithToolNames(toolInputSchema(info.name, info.paramsSchema)),
      undoable: info.undoable,
      annotations: { readOnlyHint: !info.mutates },
    };
    if (spectrogramImage) tool.spectrogramImage = true;
    if (isObjectSchema(info.resultSchema)) {
      tool.outputSchema = queuedResultSchema(info.name, shortResultSchema(info.name, info.resultSchema));
    }
    tools.push(tool);
  }
  return tools.sort((a, b) => a.name.localeCompare(b.name));
}
