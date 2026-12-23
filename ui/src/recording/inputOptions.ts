// Track input choices for the track header's input selector (T-075), derived from what the engine
// reports: audio.getDevices current.inputChannels (mono channels and stereo pairs, ADR-104) and
// midi.listInputs (plus "all_midi_in"). Pure functions, so the option list is unit-tested.
import type { MidiInput, Track, TrackInput } from "@vibe-daw/schema";

/** Params of track.setInput besides trackId: one of audioChannels / midiInput, or neither ("No input"). */
export interface InputChoice {
  audioChannels?: string[];
  midiInput?: string;
}

export interface InputOption {
  /** Stable <option> value (see inputKey). */
  value: string;
  /** Text shown in the selector (short: "1/2" when every channel is named "<device prefix> <n>"). */
  label: string;
  /** The full name (tooltip), e.g. "Test In 1/2". */
  fullLabel: string;
  choice: InputChoice;
  /** False for the track's saved input while the device does not offer it. */
  available: boolean;
}

/** Input devices the engine offers right now (null while not loaded). */
export interface InputDevices {
  audioChannels: readonly string[];
  midiInputs: readonly MidiInput[];
}

export const NO_INPUT_VALUE = "none";
export const ALL_MIDI_IN = "all_midi_in";

/** The <option> value of an input choice: "none", "audio:<json channel list>" or "midi:<id>". */
export function inputKey(choice: InputChoice | TrackInput | undefined): string {
  if (choice?.audioChannels !== undefined && choice.audioChannels.length > 0)
    return `audio:${JSON.stringify(choice.audioChannels)}`;
  if (choice?.midiInput !== undefined) return `midi:${choice.midiInput}`;
  return NO_INPUT_VALUE;
}

/** "Test In 1" + "Test In 2" -> "Test In 1/2"; names without a common prefix -> "L + R". */
export function stereoPairLabel(first: string, second: string): string {
  const firstSpace = first.lastIndexOf(" ");
  const secondSpace = second.lastIndexOf(" ");
  if (firstSpace > 0 && first.slice(0, firstSpace) === second.slice(0, secondSpace))
    return `${first}/${second.slice(secondSpace + 1)}`;
  return `${first} + ${second}`;
}

function audioLabel(channels: readonly string[]): string {
  const [first, second] = channels;
  if (first === undefined) return "No input";
  return second === undefined ? first : stereoPairLabel(first, second);
}

/** "Test In " when every channel name is "Test In <something>" (and there are several), else "". */
function commonChannelPrefix(channels: readonly string[]): string {
  const first = channels[0];
  if (first === undefined || channels.length < 2) return "";
  const prefix = first.slice(0, first.lastIndexOf(" ") + 1);
  if (prefix === "") return "";
  return channels.every(
    (channel) => channel.lastIndexOf(" ") + 1 === prefix.length && channel.startsWith(prefix),
  )
    ? prefix
    : "";
}

function midiLabel(id: string, inputs: readonly MidiInput[]): string {
  if (id === ALL_MIDI_IN) return "All MIDI inputs";
  return inputs.find((input) => input.id === id)?.name ?? id;
}

/**
 * The choices for a track's input selector: "No input", then for an audio track every stereo pair (1/2,
 * 3/4, ...) followed by every mono channel, for a MIDI track "All MIDI inputs" and every enabled MIDI
 * input. The track's current input is always in the list (marked unavailable if the device lacks it),
 * so the selector can show it. Return tracks and groups have no input.
 */
export function inputOptions(track: Track, devices: InputDevices | null): InputOption[] {
  if (track.kind === "return" || track.kind === "group") return [];
  const options: InputOption[] = [
    { value: NO_INPUT_VALUE, label: "No input", fullLabel: "No input", choice: {}, available: true },
  ];
  if (track.kind === "audio") {
    const channels = devices?.audioChannels ?? [];
    const prefix = commonChannelPrefix(channels);
    const short = (label: string): string => label.slice(prefix.length);
    for (let index = 0; index + 1 < channels.length; index += 2) {
      const pair = [channels[index] ?? "", channels[index + 1] ?? ""];
      options.push({
        value: inputKey({ audioChannels: pair }),
        label: short(audioLabel(pair)),
        fullLabel: audioLabel(pair),
        choice: { audioChannels: pair },
        available: true,
      });
    }
    for (const channel of channels) {
      options.push({
        value: inputKey({ audioChannels: [channel] }),
        label: short(channel),
        fullLabel: channel,
        choice: { audioChannels: [channel] },
        available: true,
      });
    }
  } else {
    const inputs = devices?.midiInputs ?? [];
    options.push({
      value: inputKey({ midiInput: ALL_MIDI_IN }),
      label: midiLabel(ALL_MIDI_IN, inputs),
      fullLabel: midiLabel(ALL_MIDI_IN, inputs),
      choice: { midiInput: ALL_MIDI_IN },
      available: true,
    });
    for (const input of inputs) {
      if (!input.enabled) continue;
      options.push({
        value: inputKey({ midiInput: input.id }),
        label: input.name,
        fullLabel: input.name,
        choice: { midiInput: input.id },
        available: true,
      });
    }
  }
  const current = track.input;
  if (current !== undefined) {
    const key = inputKey(current);
    const existing = options.find((option) => option.value === key);
    if (existing !== undefined) existing.available = current.available;
    else {
      const choice: InputChoice =
        current.audioChannels !== undefined
          ? { audioChannels: [...current.audioChannels] }
          : current.midiInput !== undefined
            ? { midiInput: current.midiInput }
            : {};
      const label =
        choice.audioChannels !== undefined
          ? audioLabel(choice.audioChannels)
          : midiLabel(choice.midiInput ?? "", devices?.midiInputs ?? []);
      options.push({ value: key, label, fullLabel: label, choice, available: current.available });
    }
  }
  return options;
}
