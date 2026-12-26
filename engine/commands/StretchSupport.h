#pragma once

#include "vibe/commands/CommandResult.h"
#include "vibe/model/ClipWarp.h"

#include <cmath>
#include <optional>
#include <string>

namespace vibe::commands
{
/** T-132: throws still_stretching if a render gave up waiting for the stretched audio of warped clips. */
inline void failIfStretching (const std::optional<model::PendingStretch>& pending)
{
    if (!pending)
        return;
    const auto seconds = static_cast<long long> (std::ceil (pending->estimatedSeconds));
    throw CommandFailure (ErrorCode::stillStretching,
                          "Warped or pitched clips are still being stretched, for about " + std::to_string (seconds) +
                              " s more; try again when their warp.state or pitch.state in project.get is \"ready\"",
                          nlohmann::json{{"clipIds", pending->clipIds}, {"estimatedSeconds", seconds}});
}
} // namespace vibe::commands
