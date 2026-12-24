#include "LiveWatchCommands.h"

#include "vibe/analysis/LiveSpectrum.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/LiveWatches.h"

#include <optional>
#include <string>

namespace vibe::commands
{
namespace
{
namespace sc = vibe::schema::commands;
using model::LiveTarget;

LiveTarget targetOf (const std::optional<std::string>& deviceId, const std::optional<std::string>& trackId)
{
    if (deviceId.has_value() == trackId.has_value())
        throw CommandFailure (ErrorCode::invalidParams, "params: give exactly one of deviceId and trackId",
                              nlohmann::json{{"path", "params"}});
    return deviceId ? LiveTarget{LiveTarget::Kind::device, *deviceId} : LiveTarget{LiveTarget::Kind::track, *trackId};
}
} // namespace

void registerLiveWatchCommands (CommandDispatcher& dispatcher)
{
    dispatcher.registerHandler<sc::LiveWatch> (
        [] (CommandContext& context, const schema::LiveWatchParams& params)
        {
            auto& watches = context.requireProject().liveWatches();
            const auto target = targetOf (params.deviceId, params.trackId);
            if (!watches.exists (target))
            {
                if (target.kind == LiveTarget::Kind::device)
                    throw CommandFailure (ErrorCode::deviceNotFound, "No device with id \"" + target.id + "\"",
                                          nlohmann::json{{"deviceId", target.id}});
                throw CommandFailure (ErrorCode::trackNotFound, "No track with id \"" + target.id + "\"",
                                      nlohmann::json{{"trackId", target.id}});
            }
            if (!watches.watch (target, context.caller()))
                throw CommandFailure (ErrorCode::limitExceeded,
                                      "This connection already has " +
                                          std::to_string (model::LiveWatches::maxPerOwner) +
                                          " watches (end some with live.unwatch)",
                                      nlohmann::json{{"limit", model::LiveWatches::maxPerOwner}});
            return schema::LiveWatchResult{analysis::LiveSpectrum::frequencies()};
        });

    dispatcher.registerHandler<sc::LiveUnwatch> (
        [] (CommandContext& context, const schema::LiveUnwatchParams& params)
        {
            return schema::LiveUnwatchResult{context.requireProject().liveWatches().unwatch (
                targetOf (params.deviceId, params.trackId), context.caller())};
        });
}
} // namespace vibe::commands
