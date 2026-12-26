#pragma once

namespace vibe::commands
{
class CommandDispatcher;

/** rack.create and layer.* (T-138): the layers of a track's instrument (vibe/model/Layers.h). */
void registerLayerCommands (CommandDispatcher& dispatcher);
} // namespace vibe::commands
