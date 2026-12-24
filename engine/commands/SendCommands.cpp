#include "SendCommands.h"

#include "GestureSupport.h"

#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/Master.h"
#include "vibe/model/Sends.h"
#include "vibe/model/Sidechain.h"
#include "vibe/model/Tracks.h"

#include <string>

namespace vibe::commands
{
namespace
{
namespace sc = vibe::schema::commands;

CommandFailure invalidParam (const std::string& path, const std::string& reason)
{
    return CommandFailure (ErrorCode::invalidParams, path + ": " + reason, nlohmann::json{{"path", path}});
}

tracktion::Track& requireTrack (tracktion::Edit& edit, const std::string& trackId)
{
    if (auto* track = model::findTrack (edit, trackId))
        return *track;

    throw CommandFailure (ErrorCode::trackNotFound, "No track with id \"" + trackId + "\"",
                          nlohmann::json{{"trackId", trackId}});
}

std::string kindName (schema::TrackKind kind)
{
    return nlohmann::json (kind).get<std::string>();
}

/** The sending track: a MIDI or audio track or a group (not the master, not a return track). */
tracktion::Track& requireSendingTrack (tracktion::Edit& edit, const std::string& trackId)
{
    if (model::isMasterId (trackId))
        throw invalidParam ("params.trackId",
                            "the master cannot send (only MIDI and audio tracks and groups have sends)");
    auto& track = requireTrack (edit, trackId);
    if (model::trackKind (track) == schema::TrackKind::return_)
        throw invalidParam ("params.trackId", "track \"" + trackId +
                                                  "\" is a return track; return tracks cannot send (only MIDI and "
                                                  "audio tracks and groups have sends)");
    return track;
}

/** The return track `returnTrackId` (track_not_found if unknown, invalid_params if it is not a return track). */
tracktion::AudioTrack& requireReturnTrack (tracktion::Edit& edit, const std::string& returnTrackId)
{
    if (model::isMasterId (returnTrackId))
        throw invalidParam ("params.returnTrackId",
                            "the master is not a return track (every track plays into the master already)");
    auto& found = requireTrack (edit, returnTrackId);
    auto* track = dynamic_cast<tracktion::AudioTrack*> (&found);
    if (track == nullptr || model::returnBusNumber (*track) < 0)
        throw invalidParam ("params.returnTrackId",
                            "track \"" + returnTrackId + "\" is a " + kindName (model::trackKind (found)) +
                                " track, not a return track (create one with track.create {kind: \"return\"})");
    return *track;
}

/** The existing send from `trackId` to `returnTrackId` (invalid_params if there is none). */
tracktion::AuxSendPlugin& requireSend (tracktion::Edit& edit, const std::string& trackId,
                                       const std::string& returnTrackId)
{
    auto& track = requireSendingTrack (edit, trackId);
    auto& returnTrack = requireReturnTrack (edit, returnTrackId);
    if (auto* send = model::findSend (track, model::returnBusNumber (returnTrack)))
        return *send;
    throw invalidParam ("params.returnTrackId", "track \"" + trackId + "\" has no send to return track \"" +
                                                    returnTrackId + "\" (add one with send.add)");
}
} // namespace

void registerSendCommands (CommandDispatcher& dispatcher)
{
    // The schema bounds levelDb to -100..6.
    dispatcher.registerHandler<sc::SendAdd> (
        [] (CommandContext& context, const schema::SendAddParams& params)
        {
            auto& edit = context.requireProject().edit();
            auto& track = requireSendingTrack (edit, params.trackId);
            auto& returnTrack = requireReturnTrack (edit, params.returnTrackId);
            if (model::findSend (track, model::returnBusNumber (returnTrack)) != nullptr)
                throw invalidParam ("params.returnTrackId",
                                    "track \"" + params.trackId + "\" already sends to return track \"" +
                                        params.returnTrackId + "\" (change its level with send.setLevel)");
            // T-136: returns cannot send, but a device can listen to one.
            if (model::signalReaches (&returnTrack, &track))
                throw invalidParam ("params.returnTrackId",
                                    "return track \"" + params.returnTrackId +
                                        "\" is the sidechain source of a device on the sending track (or on one that "
                                        "feeds it), so this would be a feedback loop; remove the sidechain first "
                                        "(device.setSidechain)");
            if (!model::canAddSend (track))
            {
                const auto limit = edit.engine.getEngineBehaviour().getEditLimits().maxPluginsOnTrack;
                throw CommandFailure (ErrorCode::limitExceeded,
                                      "Track \"" + params.trackId + "\" cannot hold another send (at most " +
                                          std::to_string (limit) + " devices, sends and fader per track)",
                                      nlohmann::json{{"what", "plugins"}, {"limit", limit}});
            }

            // T-101: a `gesture` (a knob turned from "no send") continues with send.setLevel calls of the same id.
            if (params.gesture)
                gesture_support::checkNewGesture (context, *params.gesture);
            auto& send = model::addSend (track, returnTrack, static_cast<float> (params.levelDb.value_or (0.0)),
                                         params.preFader.value_or (false));
            if (params.gesture)
                gesture_support::openAfterCreation (
                    context, *params.gesture, sc::SendAdd::name, "send:" + params.trackId + ":" + params.returnTrackId,
                    model::storedValuesUndoRecorder (edit, {model::sendLevelValue (send)}));
            return schema::SendAddResult{model::toSchemaTrack (track)};
        });

    dispatcher.registerHandler<sc::SendSetLevel> (
        [] (CommandContext& context, const schema::SendSetLevelParams& params)
        {
            auto& edit = context.requireProject().edit();
            auto& send = requireSend (edit, params.trackId, params.returnTrackId);
            // T-101: an optional `gesture` applies the level live.
            gesture_support::applyChange (
                context, params.gesture, sc::SendSetLevel::name, "send:" + params.trackId + ":" + params.returnTrackId,
                [&] { return model::storedValuesUndoRecorder (edit, {model::sendLevelValue (send)}); },
                [&] (model::ChangeMode mode)
                { model::setSendLevelDb (send, static_cast<float> (params.levelDb), mode); });
            return schema::SendSetLevelResult{model::toSchemaTrack (*model::findTrack (edit, params.trackId))};
        });

    dispatcher.registerHandler<sc::SendRemove> (
        [] (CommandContext& context, const schema::SendRemoveParams& params)
        {
            auto& edit = context.requireProject().edit();
            auto& send = requireSend (edit, params.trackId, params.returnTrackId);
            const tracktion::Plugin::Ptr keepAlive = &send; // alive until removed
            model::removeSend (send);
            return schema::SendRemoveResult{model::toSchemaTrack (*model::findTrack (edit, params.trackId))};
        });
}
} // namespace vibe::commands
