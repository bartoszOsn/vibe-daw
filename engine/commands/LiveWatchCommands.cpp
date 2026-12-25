#include "vibe/TimingTrace.h" // T-215 TEMP
#include "LiveWatchCommands.h"

#include "vibe/analysis/LiveSpectrum.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/LiveWatches.h"
#include "vibe/model/Transport.h"

#include <optional>
#include <string>
#include <utility>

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

[[noreturn]] void failNotFound (const LiveTarget& target)
{
    if (target.kind == LiveTarget::Kind::device)
        throw CommandFailure (ErrorCode::deviceNotFound, "No device with id \"" + target.id + "\"",
                              nlohmann::json{{"deviceId", target.id}});
    throw CommandFailure (ErrorCode::trackNotFound, "No track with id \"" + target.id + "\"",
                          nlohmann::json{{"trackId", target.id}});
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
                failNotFound (target);
            if (!watches.watch (target, context.caller()))
                throw CommandFailure (ErrorCode::limitExceeded,
                                      "This connection already has " +
                                          std::to_string (model::LiveWatches::maxPerOwner) +
                                          " watches (end some with live.unwatch)",
                                      nlohmann::json{{"limit", model::LiveWatches::maxPerOwner}});
            return schema::LiveWatchResult{analysis::LiveSpectrum::frequencies()};
        });

    // Listens in a nested message loop, as the analysis commands do: other commands wait, but live.data, meters and the
    // app go on (rpc::RpcServer).
    dispatcher.registerHandler<sc::LiveGetData> (
        [] (CommandContext& context, const schema::LiveGetDataParams& params)
        {
            auto& project = context.requireProject();
            const auto target = targetOf (params.deviceId, params.trackId);
            if (!project.liveWatches().exists (target))
                failNotFound (target);
            if (context.engine().getDeviceManager().deviceManager.getCurrentAudioDevice() == nullptr)
                throw CommandFailure (ErrorCode::notSupported, "No audio device is open, so nothing sounds live",
                                      nlohmann::json{{"reason", "no_audio_device"}});

            vibe::trace::mark ("capture-start");
            auto data = project.liveWatches().capture (
                target, [] { juce::MessageManager::getInstance()->runDispatchLoopUntil (5); });
            vibe::trace::mark ("capture-end");
            if (!data)
                failNotFound (target);

            const bool full = params.fullSpectrum.value_or (false);
            if (!full)
            {
                data->output.spectrum = analysis::LiveSpectrum::bandsOf (data->output.spectrum);
                if (data->input)
                    data->input->spectrum = analysis::LiveSpectrum::bandsOf (data->input->spectrum);
            }
            schema::LiveGetDataResult result;
            result.deviceId = std::move (data->deviceId);
            result.trackId = std::move (data->trackId);
            result.playing = model::isActuallyPlaying (project.edit());
            result.frequencies =
                full ? analysis::LiveSpectrum::frequencies() : analysis::LiveSpectrum::bandFrequencies();
            result.input = std::move (data->input);
            result.output = std::move (data->output);
            result.gainReductionDb = data->gainReductionDb;
            return result;
        });

    dispatcher.registerHandler<sc::LiveUnwatch> (
        [] (CommandContext& context, const schema::LiveUnwatchParams& params)
        {
            return schema::LiveUnwatchResult{context.requireProject().liveWatches().unwatch (
                targetOf (params.deviceId, params.trackId), context.caller())};
        });
}
} // namespace vibe::commands
