#pragma once

namespace vibe::commands
{
class CommandDispatcher;

/** Registers the handler of drumSynth.getWaveform (T-144). See schema/commands/drumSynth.getWaveform.json. */
void registerDrumSynthCommands (CommandDispatcher& dispatcher);
} // namespace vibe::commands
