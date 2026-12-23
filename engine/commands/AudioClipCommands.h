#pragma once

namespace vibe::commands
{
class CommandDispatcher;

/** Registers the handlers of the audio clip commands (clip.importAudio, T-021). See schema/commands/clip.*.json. */
void registerAudioClipCommands (CommandDispatcher& dispatcher);
} // namespace vibe::commands
