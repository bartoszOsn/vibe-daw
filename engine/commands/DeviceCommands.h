#pragma once

namespace vibe::commands
{
class CommandDispatcher;

/** Registers the handlers of the device chain commands (device.addInstrument, addEffect, remove, move, setBypass).
    See schema/commands/device.*.json. */
void registerDeviceCommands (CommandDispatcher& dispatcher);
} // namespace vibe::commands
