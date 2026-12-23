#pragma once

namespace vibe::commands
{
class CommandDispatcher;

/** Registers the handlers of the send commands (T-048): send.add, send.setLevel and send.remove. See
    schema/commands/ and vibe/model/Sends.h for their semantics. */
void registerSendCommands (CommandDispatcher& dispatcher);
} // namespace vibe::commands
