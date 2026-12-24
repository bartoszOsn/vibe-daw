#pragma once

#include "vibe/model/PluginEditors.h"

#include <nlohmann/json.hpp>

namespace vibe::commands
{
class CommandContext;

/** The method that records a finished plugin-editor gesture (T-044): device.setParameter. */
inline constexpr const char* parameterGestureMethod = "device.setParameter";

/**
    Prepares recording a finished plugin-editor gesture (model::ParameterGesture) through the command layer:
    notes the gesture's start value in `context` (not for an automated parameter: the editor showed the played value
   then, and undo restores the command value) and returns the params of the device.setParameter call
    (parameterGestureMethod) that sets the end value. That call then records one undo step from the start to the
    end value (the plugin already has the end value), marks the project changed and, sent through the RPC server,
    broadcasts project.changed. Run the command soon after, in order with other commands (the desktop app queues
    it with rpc::RpcServer::submitLocalCommand). Message thread only.
*/
[[nodiscard]] nlohmann::json parameterGestureCommand (CommandContext& context, const model::ParameterGesture& gesture);
} // namespace vibe::commands
