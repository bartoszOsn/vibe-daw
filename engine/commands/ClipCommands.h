#pragma once

namespace vibe::commands
{
class CommandDispatcher;

/** Registers the handlers of the MIDI clip and note commands (clip.createMidi, clip.delete, clip.move,
    clip.resize, notes.add, notes.remove, notes.list, notes.update, notes.split, notes.quantize, notes.humanize,
    notes.transpose). See schema/commands/clip.*.json and notes.*.json. */
void registerClipCommands (CommandDispatcher& dispatcher);
} // namespace vibe::commands
