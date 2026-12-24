#include "vibe/commands/TransportButtonCommands.h"

#include "TransportCommands.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/schema/Commands.h"

namespace vibe::commands
{
namespace sc = vibe::schema::commands;

std::optional<std::string_view> commandForTransportButton (CommandDispatcher& dispatcher, audio::TransportButton button)
{
    auto* project = dispatcher.context().project();
    if (project == nullptr)
        return std::nullopt;

    const auto state = currentTransportState (*project);
    switch (button)
    {
    case audio::TransportButton::playPause:
        return state.playing ? sc::TransportPause::name : sc::TransportPlay::name;
    case audio::TransportButton::start:
        if (!state.playing && !state.recording.active)
            return sc::TransportPlay::name;
        break;
    case audio::TransportButton::stop:
        return sc::TransportStop::name;
    case audio::TransportButton::record:
        return state.recording.active ? sc::TransportPause::name : sc::TransportRecord::name;
    case audio::TransportButton::recordExit:
        if (state.recording.active)
            return sc::TransportPause::name;
        break;
    }
    return std::nullopt;
}
} // namespace vibe::commands
