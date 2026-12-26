#pragma once

namespace vibe::commands
{
class CommandDispatcher;

/** Registers analysis.analyze (the agent's "ears": loudness, bands and spectrogram of the master or tracks, T-063)
    and analysis.audition (a plugin or preset played alone in a temporary edit, T-065). */
void registerAnalysisCommands (CommandDispatcher& dispatcher);
/** Registers analysis.masking (which tracks hide each other, T-150). */
void registerMaskingCommand (CommandDispatcher& dispatcher);
} // namespace vibe::commands
