#pragma once

namespace vibe::commands
{
class CommandDispatcher;

/** Registers the handlers of the plugin editor window commands (device.openEditor, device.closeEditor, T-044).
    See schema/commands/device.openEditor.json and vibe/model/PluginEditors.h. */
void registerPluginEditorCommands (CommandDispatcher& dispatcher);
} // namespace vibe::commands
