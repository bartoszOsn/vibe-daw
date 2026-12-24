#pragma once

namespace vibe::commands
{
class CommandDispatcher;

/** Registers the handlers of the built-in Sampler commands (sampler.*: T-045, T-147).
    See schema/commands/sampler.*.json. */
void registerSamplerCommands (CommandDispatcher& dispatcher);
} // namespace vibe::commands
