#pragma once

namespace vibe::commands
{
class CommandDispatcher;

/** Registers the handlers of the transport.* commands (transport.get, transport.play, transport.stop,
    transport.setPosition, transport.setTempo, transport.setTimeSignature, transport.setLoop). See
    schema/commands/transport.*.json for their semantics. */
void registerTransportCommands (CommandDispatcher& dispatcher);
} // namespace vibe::commands
