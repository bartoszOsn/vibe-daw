#pragma once

#include "vibe/audio/TransportButtons.h"

#include <optional>
#include <string_view>

namespace vibe::commands
{
class CommandDispatcher;

/** T-190: the command the UI's button with the same name sends now (ui/src/components/Transport.tsx): play/pause and
    record depend on the transport state, so call this right before dispatching. nullopt: nothing to do (no open
   project; recordExit while not recording; start while playing or recording). Message thread, between commands. */
[[nodiscard]] std::optional<std::string_view> commandForTransportButton (CommandDispatcher& dispatcher,
                                                                         audio::TransportButton button);
} // namespace vibe::commands
