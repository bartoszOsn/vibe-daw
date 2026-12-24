#pragma once

namespace vibe::commands
{
class CommandDispatcher;

/** Registers the handlers of the live note commands (T-125): track.noteOn, track.noteOff, track.playNote. See
    schema/commands/track.*.json for their semantics and model::LiveNotes for the notes' lifetime. */
void registerLiveNoteCommands (CommandDispatcher& dispatcher);
} // namespace vibe::commands
