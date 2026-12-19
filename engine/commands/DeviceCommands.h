#pragma once

namespace vibe::commands
{
class CommandDispatcher;

/** Registers the handlers of the device commands (device.addInstrument). See schema/commands/device.*.json. */
void registerDeviceCommands (CommandDispatcher& dispatcher);
} // namespace vibe::commands
