#include "MixerCommands.h"

#include "vibe/EngineHost.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/Master.h"
#include "vibe/model/Meters.h"
#include "vibe/model/Mixer.h"
#include "vibe/model/Tracks.h"

#include <string>

namespace vibe::commands
{
namespace
{
namespace sc = vibe::schema::commands;

tracktion::AudioTrack& requireTrack (tracktion::Edit& edit, const std::string& trackId)
{
    if (auto* track = model::findTrack (edit, trackId))
        return *track;

    throw CommandFailure (ErrorCode::trackNotFound, "No track with id \"" + trackId + "\"",
                          nlohmann::json{{"trackId", trackId}});
}

/** A track (not the master) for track.setMute / track.setSolo; the master has neither (invalid_params). */
tracktion::AudioTrack& requireNonMasterTrack (tracktion::Edit& edit, const std::string& trackId,
                                              const std::string& what)
{
    if (model::isMasterId (trackId))
        throw CommandFailure (ErrorCode::invalidParams, "params.trackId: the master has no " + what,
                              nlohmann::json{{"path", "params.trackId"}});
    return requireTrack (edit, trackId);
}
} // namespace

void registerMixerCommands (CommandDispatcher& dispatcher)
{
    // The schema bounds the values (volumeDb -100..6, pan -1..1); setting the current value records nothing.
    // trackId "master" changes the master (T-049); the result then has `master` instead of `track`.
    dispatcher.registerHandler<sc::MixerSetVolume> (
        [] (CommandContext& context, const schema::MixerSetVolumeParams& params)
        {
            auto& edit = context.requireProject().edit();
            schema::MixerSetVolumeResult result;
            if (model::isMasterId (params.trackId))
            {
                model::setMasterVolumeDb (edit, static_cast<float> (params.volumeDb));
                result.master = model::toSchemaMaster (edit);
                return result;
            }
            auto& track = requireTrack (edit, params.trackId);
            model::setTrackVolumeDb (track, static_cast<float> (params.volumeDb));
            result.track = model::toSchemaTrack (track);
            return result;
        });

    dispatcher.registerHandler<sc::MixerSetPan> (
        [] (CommandContext& context, const schema::MixerSetPanParams& params)
        {
            auto& edit = context.requireProject().edit();
            schema::MixerSetPanResult result;
            if (model::isMasterId (params.trackId))
            {
                model::setMasterPan (edit, static_cast<float> (params.pan));
                result.master = model::toSchemaMaster (edit);
                return result;
            }
            auto& track = requireTrack (edit, params.trackId);
            model::setTrackPan (track, static_cast<float> (params.pan));
            result.track = model::toSchemaTrack (track);
            return result;
        });

    dispatcher.registerHandler<sc::TrackSetMute> (
        [] (CommandContext& context, const schema::TrackSetMuteParams& params)
        {
            auto& track = requireNonMasterTrack (context.requireProject().edit(), params.trackId, "mute");
            model::setTrackMuted (track, params.muted);
            return schema::TrackSetMuteResult{model::toSchemaTrack (track)};
        });

    dispatcher.registerHandler<sc::TrackSetSolo> (
        [] (CommandContext& context, const schema::TrackSetSoloParams& params)
        {
            auto& track = requireNonMasterTrack (context.requireProject().edit(), params.trackId, "solo");
            model::setTrackSoloed (track, params.soloed);
            return schema::TrackSetSoloResult{model::toSchemaTrack (track)};
        });

    // T-050: level meters (read-only; only loads the meters' atomics).
    dispatcher.registerHandler<sc::MixerGetMeters> (
        [] (CommandContext& context, const schema::MixerGetMetersParams&)
        { return model::readMeters (context.requireProject().edit(), masterOutputMeter (context.engine())); });
}
} // namespace vibe::commands
