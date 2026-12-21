#pragma once

namespace vibe::commands
{
class CommandDispatcher;

/** Registers the handlers of the automation commands (T-077): automation.listTargets, automation.get,
    automation.setPoints, automation.removePoints and automation.setEnabled. See schema/commands/ and
    vibe/model/Automation.h for their semantics. */
void registerAutomationCommands (CommandDispatcher& dispatcher);
} // namespace vibe::commands
