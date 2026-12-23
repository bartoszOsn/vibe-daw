#pragma once

namespace vibe::commands
{
class CommandDispatcher;

/** Registers the handlers of the built-in Sampler commands (sampler.setSounds, sampler.getSounds; T-045).
    See schema/commands/sampler.*.json. */
void registerSamplerCommands (CommandDispatcher& dispatcher);
} // namespace vibe::commands
