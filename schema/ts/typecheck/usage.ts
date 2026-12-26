// Compile-time checks of the generated types (checked by `tsc --noEmit`, never executed).
import {
  commandNames,
  commandRegistry,
  type CommandName,
  type CommandParams,
  type CommandResult,
  notificationRegistry,
  type NotificationName,
  type NotificationParams,
  type MixerMeters,
  type Project,
  type ProjectNewParams,
} from "../index.js";

type Equal<A, B> = (<T>() => T extends A ? 1 : 2) extends <T>() => T extends B ? 1 : 2 ? true : false;
function assertType<T extends true>(): T | undefined {
  return undefined;
}

// The method -> types map drives a typed JSON-RPC call signature.
type Call = <N extends CommandName>(method: N, params: CommandParams<N>) => Promise<CommandResult<N>>;

export async function exampleSession(call: Call): Promise<number> {
  const created = await call("project.new", { tempoBpm: 128, timeSignature: { numerator: 7, denominator: 8 } });
  const project: Project = await call("project.get", {});
  const undone = await call("edit.undo", {});
  // @ts-expect-error unknown params are rejected
  await call("project.new", { tempo: 120 });
  // @ts-expect-error unknown commands are rejected
  await call("project.delete", {});
  const kinds = project.tracks.map((t) => (t.kind === "audio" ? 1 : 0));
  return created.project.tempoBpm + kinds.length + (undone.applied ? 1 : 0);
}

// Optional fields stay optional; the result of project.get is the shared Project type.
const empty: ProjectNewParams = {};
assertType<Equal<CommandResult<"project.get">, Project>>();
assertType<Equal<(typeof commandNames)[number], CommandName>>();
export const registryCheck: boolean =
  commandRegistry["project.get"].name === "project.get" &&
  !commandRegistry["project.get"].undoable &&
  !commandRegistry["project.get"].mutates &&
  commandRegistry["project.new"].mutates &&
  !!empty;

// Engine -> client notifications are typed from schema/notifications.
assertType<
  Equal<
    NotificationName,
    | "live.data"
    | "live.ended"
    | "mixer.meters"
    | "project.changed"
    | "samples.previewEnded"
    | "transport.buttonRefused"
    | "transport.recordingProgress"
  >
>();
// T-050: mixer.meters carries the same data as the mixer.getMeters result.
assertType<Equal<NotificationParams<"mixer.meters">, MixerMeters>>();
assertType<Equal<CommandResult<"mixer.getMeters">, MixerMeters>>();
// T-073: recording progress lists the take recorded so far per track.
export function takeEnd(params: NotificationParams<"transport.recordingProgress">): number {
  return params.takes.reduce((end, take) => Math.max(end, take.end), params.startBeat);
}
// T-074: MIDI takes also carry the notes recorded so far (absent for audio takes).
export function heldNotes(params: NotificationParams<"transport.recordingProgress">): number {
  return params.takes.reduce((count, take) => count + (take.notes?.filter((note) => note.held).length ?? 0), 0);
}
export function onNotification(method: NotificationName, params: NotificationParams<"project.changed">): number {
  const tracks = params.project?.tracks.length ?? 0;
  return notificationRegistry[method].name.length + params.version + tracks + params.cause.length;
}
