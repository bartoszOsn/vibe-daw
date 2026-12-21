#pragma once

#include "vibe/model/Project.h"

namespace vibe::commands
{
class CommandDispatcher;

/** The transport state transport.get returns for `project` (incl. the A/B pair, T-080). First restarts playback
    that Tracktion stopped on its own (PlaybackController), so `playing` (the real play-head state) has no gap while
    Tracktion rebuilds its playback graph. */
[[nodiscard]] schema::TransportState currentTransportState (model::Project& project);

/** Registers the handlers of the transport.* commands (transport.get, transport.play, transport.stop,
    transport.setPosition, transport.setTempo, transport.setTimeSignature, transport.setLoop). See
    schema/commands/transport.*.json for their semantics. */
void registerTransportCommands (CommandDispatcher& dispatcher);
} // namespace vibe::commands
