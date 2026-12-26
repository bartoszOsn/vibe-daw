// T-208: the tool batch_edit (command edit.batch) for an agent, which knows tools and not commands:
//  - an entry may name a tool (set_volume_mixer) or a command (mixer.setVolume);
//  - `results: "ids"` returns only ids instead of the result of every command.
// The description is this server's own, because the one in schema/ explains the command to callers of the engine.
// test/batchEdit.test.ts checks its list of allowed tools against the command registry.
import type { JsonSchema } from "@vibe-daw/schema";
import { ArgumentError } from "./argumentError.js";
import { asObject, idsResult, shortResult } from "./shortResults.js";
import type { ToolDefinition } from "./tools.js";

export const BATCH_COMMAND = "edit.batch";

export const BATCH_DESCRIPTION =
  "Run several undoable tools as ONE undo step, all-or-nothing: they run in order, each seeing the changes of the ones " +
  "before. If one fails, everything already applied is rolled back and its error is returned with data.index (position " +
  "in commands) and data.method added; a data.path of that call is prefixed with " +
  '"params.commands[i]." (e.g. "params.commands[1].params.start"). ' +
  "Allowed are the undoable tools: everything that changes automation, clips, notes, devices, racks and layers, the mixer, " +
  "samplers, sends and tracks (not open_editor_device, close_editor_device, set_armed_track, note_on_track, note_off_track, " +
  "play_note_track), and set_tempo_transport, set_time_signature_transport and set_loop_transport. Everything else, also " +
  "tools that only read and a batch in a batch, fails with invalid_params, an unknown name with unknown_command. " +
  'To use what an earlier command of the batch returned, e.g. a new id, pass {"$result": 0, "path": "clip.id"} in place ' +
  'of any value in params, also in lists: here clip.id in the full result of commands[0]. "noteIds" is a whole list, ' +
  '"tracks[0].clips[1].id" one item; describe_tool shows the result fields of each tool. ' +
  "At most 256 commands (limit_exceeded). A batch that changes nothing (e.g. an empty list) adds no undo step. " +
  'Undoable: undo_edit reports the label (default "edit.batch") as its description.\n\n' +
  "During a long batch playback goes on with the project as it was; stop_transport and pause_transport act at once " +
  "(a take is in the project only after the batch). Your other calls, also reads, wait for its end.\n\n" +
  'With many commands use results: "ids" (values the engine limited or rounded are not reported then). "full" can be ' +
  "very large for move_track, group_track and ungroup_track, which return all tracks each time (50 moves of 20 tracks: " +
  "hundreds of KB).";

const METHOD_DESCRIPTION = 'Tool name (move_clip) or command name ("clip.move").';

/** The commands an agent sees as tools that a batch accepts. */
export function isBatchable(tool: ToolDefinition): boolean {
  return tool.undoable && tool.command !== BATCH_COMMAND;
}

/** The schema of one entry (type BatchCommand), for the tool list and for describe_tool. */
export function batchEntrySchema(entry: JsonSchema): JsonSchema {
  const properties = asObject(entry["properties"]) ?? {};
  return {
    ...entry,
    properties: {
      ...properties,
      method: { description: METHOD_DESCRIPTION, type: "string", examples: ["move_clip"] },
      params: {
        ...asObject(properties["params"]),
        description:
          "Arguments as for a single call of the tool, but without gesture (invalid_params): each change applies " +
          'once. Any value can be a reference {"$result": <position of an earlier command>, "path": "clip.id"}. ' +
          "Default: {}.",
      },
    },
  };
}

export function batchInputSchema(paramsSchema: JsonSchema & { type: "object" }): JsonSchema & { type: "object" } {
  const properties = asObject(paramsSchema["properties"]) ?? {};
  const commands = asObject(properties["commands"]) ?? {};
  return {
    ...paramsSchema,
    properties: {
      ...properties,
      commands: { ...commands, items: batchEntrySchema(asObject(commands["items"]) ?? {}) },
      results: {
        description:
          '"full": results[i] is what the tool returns by itself. "ids": only ids: of everything created (for ' +
          "duplicated tracks also their clips and devices) and of the object changed or removed. Existing tracks, notes " +
          "and mixer levels that a tool returns as a list are left out, so a result can be {}. Errors are complete " +
          "either way.",
        type: "string",
        enum: ["full", "ids"],
        default: "full",
      },
    },
  };
}

/** The result schema for describe_tool: what an entry of `results` is depends on the argument of that name. */
export function batchResultSchema(resultSchema: JsonSchema): JsonSchema {
  const properties = asObject(resultSchema["properties"]) ?? {};
  const results = asObject(properties["results"]) ?? {};
  const description =
    'What the tool returns by itself. With results "ids" only its ids, in the same structure ({} if there are none).';
  return {
    ...resultSchema,
    properties: { ...properties, results: { ...results, items: { ...asObject(results["items"]), description } } },
  };
}

/** Other words an agent may use for those in the tool names. */
const SYNONYMS: ReadonlyMap<string, string> = new Map([
  ["add", "create"],
  ["insert", "create"],
  ["new", "create"],
  ["delete", "remove"],
  ["change", "update"],
  ["edit", "update"],
  ["modify", "update"],
  ["unmute", "mute"],
  ["unsolo", "solo"],
  ["colour", "color"],
  ["quantise", "quantize"],
]);

/** Actions that have a tool of their own for some objects only: update_clip renames and mutes a clip. */
const COVERED_BY_UPDATE: ReadonlySet<string> = new Set(["mute", "rename"]);

/** The parts of a tool or command name: "mixer.setVolume" and "set_volume_mixer" both give mixer, set, volume. */
function words(name: string): string[] {
  const snake = name.replace(/([a-z0-9])([A-Z])/g, "$1_$2").toLowerCase();
  return snake
    .split(/[^a-z0-9]+/)
    .filter((word) => word.length > 0)
    .map((word) => word.replace(/s$/, ""))
    .map((word) => SYNONYMS.get(word) ?? word);
}

/**
 * Up to three tools that `name` may mean. A shared word counts more the fewer tools have it, so set_track_volume gives
 * set_volume_mixer and not another set_..._track. Nothing if only the verb is shared, or a word that says too little.
 */
function similarTools(name: string, tools: readonly ToolDefinition[]): string[] {
  const candidates = tools.filter(isBatchable).map((tool) => ({ name: tool.name, own: new Set(words(tool.name)) }));
  const weight = (word: string): number =>
    Math.log(1 + candidates.length / Math.max(1, candidates.filter(({ own }) => own.has(word)).length));
  const total = (list: Iterable<string>): number => [...list].reduce((sum, word) => sum + weight(word), 0);

  // The verb is the first word: of the name, or after the noun of a command name (track.setVolume).
  const [verb = ""] = words(name.replace(/^(mcp__.*__|\w+\.)/, ""));
  const verbs = new Set(tools.map((tool) => words(tool.name)[0]));
  const wanted = new Set(words(name));
  if (COVERED_BY_UPDATE.has(verb)) wanted.add("update");
  const actions = new Set([...(verbs.has(verb) ? [verb] : []), "update"]);

  const matches = candidates
    .map(({ name: tool, own }) => {
      const shared = [...own].filter((word) => wanted.has(word));
      const score = total(shared);
      return { tool, shared, score, fit: score / total(new Set([...own, ...wanted])) };
    })
    .filter(({ shared }) => shared.some((word) => !actions.has(word)));
  const best = Math.max(0, ...matches.map(({ score }) => score));
  const close = matches.filter(({ score }) => score >= best * 0.8);
  if (close.filter(({ score }) => score === best).length > 3) return [];
  return close
    .sort((a, b) => b.score - a.score || b.fit - a.fit)
    .slice(0, 3)
    .map(({ tool }) => tool);
}

type Convert = (tool: ToolDefinition, args: Record<string, unknown>) => Record<string, unknown>;

/**
 * The engine's params for a batch_edit call: tool names become command names, and the arguments of each entry are
 * converted by `convert`, as for a single call of its tool. What has the wrong shape or cannot be batched goes to the
 * engine unchanged, which reports it with its index and path.
 */
export function batchParams(
  args: Record<string, unknown>,
  tools: readonly ToolDefinition[],
  convert: Convert,
): { params: Record<string, unknown>; ids: boolean } {
  const { results = "full", ...params } = args;
  if (results !== "full" && results !== "ids") {
    throw new ArgumentError("invalid_params", 'params.results: expected "full" or "ids"', { path: "params.results" });
  }
  const { commands } = params;
  if (Array.isArray(commands)) {
    params["commands"] = commands.map((entry: unknown, index) => {
      const object = asObject(entry);
      const method = object?.["method"];
      if (!object || typeof method !== "string") return entry;
      const tool = tools.find((candidate) => candidate.name === method || candidate.command === method);
      if (!tool) {
        const path = `params.commands[${index}].method`;
        const similar = similarTools(method, tools);
        const hint =
          similar.length > 0
            ? `did you mean ${similar.join(" or ")}?`
            : "write the name of an undoable tool from the tool list, e.g. move_clip";
        throw new ArgumentError("unknown_command", `${path}: unknown tool or command "${method}"; ${hint}`, {
          index,
          method,
          path,
        });
      }
      const entryParams = isBatchable(tool) ? asObject(object["params"]) : undefined;
      return {
        ...object,
        method: tool.command,
        ...(entryParams ? { params: convert(tool, entryParams) } : {}),
      };
    });
  }
  return { params, ids: results === "ids" };
}

/** Shortens the result of each command; `params` are those the engine got. */
export function batchResult(result: unknown, params: Record<string, unknown>, ids: boolean): unknown {
  const object = asObject(result);
  const commands = params["commands"];
  if (!object || !Array.isArray(object["results"]) || !Array.isArray(commands)) return result;
  const results = object["results"].map((entry: unknown, index) => {
    const command = String(asObject(commands[index])?.["method"]);
    return ids ? idsResult(command, entry) : shortResult(command, entry);
  });
  return { ...object, results };
}
