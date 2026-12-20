#pragma once

namespace vibe::commands
{
class CommandDispatcher;

/** Registers analysis.analyze (the agent's "ears": loudness, bands and spectrogram of the master or tracks, T-063). */
void registerAnalysisCommands (CommandDispatcher& dispatcher);
} // namespace vibe::commands
