// T-208: what an agent gets back is in its context for the rest of the session, so this server leaves out what a call did
// not ask for. The engine's results stay as they are. Every tool description says what is missing and how to get it.
//
//  - Tools that change tracks return each track with `clipCount` instead of `clips` (type TrackWithoutClips).
//  - get_project and list_tracks take `trackIds` and `clips`; without them they return everything.
//  - `batch_edit {results: "ids"}` reduces the result of each command to ids (batchEdit.ts).
import { resultDocs, typeDocs, type CommandName, type JsonSchema } from "@vibe-daw/schema";
import { ArgumentError } from "./argumentError.js";

type JsonObject = Record<string, unknown>;

export function asObject(value: unknown): JsonObject | undefined {
  return typeof value === "object" && value !== null && !Array.isArray(value) ? (value as JsonObject) : undefined;
}

/** Commands that change tracks which exist (or are new and empty). Not track.duplicate: the ids of its clips are new. */
export const COMMANDS_WITHOUT_CLIPS: ReadonlySet<string> = new Set([
  "mixer.setPan",
  "mixer.setVolume",
  "send.add",
  "send.remove",
  "send.setLevel",
  "track.create",
  "track.group",
  "track.move",
  "track.rename",
  "track.setArmed",
  "track.setColor",
  "track.setInput",
  "track.setMonitor",
  "track.setMute",
  "track.setSolo",
  "track.ungroup",
]);

/** Queries with the arguments `trackIds` and `clips`, which only this server knows. */
export const TRACK_FILTER_COMMANDS: ReadonlySet<string> = new Set(["project.get", "track.list"]);

export const WITHOUT_CLIPS_NOTE =
  "TrackWithoutClips has clipCount instead of clips: list_tracks {trackIds} returns the clips.";
export const TRACK_FILTER_NOTE =
  "Complete by default. For a large project use clips: false first, then trackIds for the tracks you need.";

const TRACK = "Track";
const TRACK_WITHOUT_CLIPS = "TrackWithoutClips";

// -- results -----------------------------------------------------------------------------------

function withoutClips(track: unknown): unknown {
  const object = asObject(track);
  if (!object || !Array.isArray(object["clips"])) return track;
  const count = object["clips"].length;
  return Object.fromEntries(
    Object.entries(object).map(([key, value]) => (key === "clips" ? ["clipCount", count] : [key, value])),
  );
}

/** The result of a command as its tool returns it: tracks without clips where the command only changes tracks. */
export function shortResult(command: string, result: unknown): unknown {
  const object = asObject(result);
  if (!object || !COMMANDS_WITHOUT_CLIPS.has(command)) return result;
  return Object.fromEntries(
    Object.entries(object).map(([key, value]) => [
      key,
      Array.isArray(value) ? value.map(withoutClips) : withoutClips(value),
    ]),
  );
}

/** Results that list objects which existed before and keep their ids: every track, or the notes and faders asked for. */
const EXISTING_OBJECTS: Readonly<Record<string, string>> = {
  "key.remove": "keyChanges",
  "mixer.adjust": "levels",
  "notes.humanize": "notes",
  "notes.quantize": "notes",
  "notes.transpose": "notes",
  "notes.update": "notes",
  "track.group": "tracks",
  "track.move": "tracks",
  "track.ungroup": "tracks",
};

/** Only the ids in `value`, in the same structure; undefined if there are none. */
function onlyIds(value: unknown): unknown {
  if (Array.isArray(value)) {
    const items = value.map(onlyIds).filter((item) => item !== undefined);
    return items.length === 0 ? undefined : items;
  }
  const object = asObject(value);
  if (!object) return undefined;
  const entries = Object.entries(object).flatMap(([key, child]): [string, unknown][] => {
    // A pluginId names a kind of device, not an object of the project.
    const isId = (key === "id" || key.endsWith("Id")) && key !== "pluginId" && typeof child === "string";
    const isIds = key.endsWith("Ids") && Array.isArray(child);
    if (isId || isIds) return [[key, child]];
    const ids = onlyIds(child);
    return ids === undefined ? [] : [[key, ids]];
  });
  return entries.length === 0 ? undefined : Object.fromEntries(entries);
}

/** The result of a command for `results: "ids"`: the ids of all it created, and of the object it changed or removed. */
export function idsResult(command: string, result: unknown): unknown {
  const entries = Object.entries(asObject(result) ?? {})
    .filter(([key]) => EXISTING_OBJECTS[command] !== key)
    .map(([key, value]) => {
      // A track that was changed: its id is enough, its devices and sends are not new.
      const track = COMMANDS_WITHOUT_CLIPS.has(command) ? asObject(value) : undefined;
      return [key, track ? { id: track["id"] } : value];
    });
  return onlyIds(Object.fromEntries(entries)) ?? {};
}

// -- get_project and list_tracks ---------------------------------------------------------------

export interface TrackFilter {
  trackIds?: string[];
  clips: boolean;
}

/** Splits the arguments of get_project or list_tracks into the filter and what the engine gets. */
export function splitTrackFilter(args: JsonObject): { filter: TrackFilter; params: JsonObject } {
  const { trackIds, clips = true, ...params } = args;
  if (typeof clips !== "boolean") {
    throw new ArgumentError("invalid_params", "params.clips: expected a boolean", { path: "params.clips" });
  }
  if (trackIds === undefined) return { filter: { clips }, params };
  if (!Array.isArray(trackIds) || trackIds.length === 0 || !trackIds.every((id) => typeof id === "string")) {
    throw new ArgumentError(
      "invalid_params",
      "params.trackIds: expected a list of at least one track id (leave it out for all tracks)",
      { path: "params.trackIds" },
    );
  }
  return { filter: { trackIds, clips }, params };
}

/** Applies the filter to the `tracks` of a result; an id without a track is an error, never a shorter answer. */
export function filterTracks(result: unknown, { trackIds, clips }: TrackFilter): unknown {
  const object = asObject(result);
  if (!object || !Array.isArray(object["tracks"])) return result;
  let tracks: unknown[] = object["tracks"];
  if (trackIds !== undefined) {
    const idOf = (track: unknown): unknown => asObject(track)?.["id"];
    const known = new Set(tracks.map(idOf));
    const missing = trackIds.find((id) => !known.has(id));
    if (missing !== undefined) {
      const hint = missing === "master" ? ' (the master is not in tracks; get_project returns it as "master")' : "";
      throw new ArgumentError("track_not_found", `no track with id "${missing}"${hint}`, { trackId: missing });
    }
    const wanted = new Set<unknown>(trackIds);
    tracks = tracks.filter((track) => wanted.has(idOf(track)));
  }
  return { ...object, tracks: clips ? tracks : tracks.map(withoutClips) };
}

// -- schemas -----------------------------------------------------------------------------------

export function trackFilterInputSchema(paramsSchema: JsonSchema & { type: "object" }): JsonSchema & { type: "object" } {
  return {
    ...paramsSchema,
    properties: {
      ...asObject(paramsSchema["properties"]),
      trackIds: {
        description:
          "Return only these tracks, in arrangement order (a group without the tracks in it). Default: all. An unknown " +
          "id fails with track_not_found, an empty list with invalid_params.",
        type: "array",
        items: { type: "string" },
        minItems: 1,
      },
      clips: {
        description: "false: clipCount instead of the clips of each track (type TrackWithoutClips).",
        type: "boolean",
        default: true,
      },
    },
  };
}

export function trackWithoutClipsSchema(track: JsonSchema): JsonSchema {
  const properties = Object.entries(asObject(track["properties"]) ?? {}).map(([key, value]) =>
    key === "clips"
      ? ["clipCount", { description: "Number of clips on the track.", type: "integer", minimum: 0 }]
      : [key, value],
  );
  return {
    ...track,
    title: TRACK_WITHOUT_CLIPS,
    description: "A Track with clipCount instead of clips. list_tracks {trackIds} returns the clips.",
    properties: Object.fromEntries(properties) as JsonObject,
    required: (track["required"] as string[]).map((key) => (key === "clips" ? "clipCount" : key)),
  };
}

/** A copy of a schema in which `change` replaced every node that is a Track, in full or as a reference. */
function mapTracks(node: unknown, change: (track: JsonSchema) => JsonSchema): unknown {
  if (Array.isArray(node)) return node.map((item) => mapTracks(item, change));
  const object = asObject(node);
  if (!object) return node;
  if (object["title"] === TRACK || object["$ref"] === `#/types/${TRACK}`) return change(object);
  return Object.fromEntries(Object.entries(object).map(([key, value]) => [key, mapTracks(value, change)]));
}

/** The result schema of a command, changed to what its tool returns. */
export function shortResultSchema<T extends JsonSchema>(command: string, schema: T): T {
  const short = (track: JsonSchema): JsonSchema =>
    "$ref" in track ? { ...track, $ref: `#/types/${TRACK_WITHOUT_CLIPS}` } : trackWithoutClipsSchema(track);
  if (COMMANDS_WITHOUT_CLIPS.has(command)) return mapTracks(schema, short) as T;
  if (TRACK_FILTER_COMMANDS.has(command)) {
    return mapTracks(schema, (track) => ({ anyOf: [track, short(track)] })) as T;
  }
  return schema;
}

/** The result schema of a command's tool with type references, for describe_tool. */
export function toolResultDoc(command: CommandName): JsonSchema {
  const schema = resultDocs[command];
  const { $ref } = schema;
  // get_project: only its own Project has two forms of a track, so the type is written out here instead of changed.
  const project =
    TRACK_FILTER_COMMANDS.has(command) && typeof $ref === "string" ? typeDocs[$ref.replace("#/types/", "")] : undefined;
  return shortResultSchema(command, project ?? schema);
}
