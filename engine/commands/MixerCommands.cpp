#include "MixerCommands.h"

#include "GestureSupport.h"

#include "vibe/EngineHost.h"
#include "vibe/audio/TrackFader.h"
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
/** T-101: adds the fader of a track that has none (projects from before T-047); true if it did. */
bool createFader (tracktion::AudioTrack& track)
{
    if (model::findFader (track) != nullptr)
        return false;
    model::ensureFader (track);
    return true;
}
} // namespace

void registerMixerCommands (CommandDispatcher& dispatcher)
{
    // The schema bounds the values (volumeDb -100..6, pan -1..1); setting the current value records nothing.
    // trackId "master" changes the master (T-049); the result then has `master` instead of `track`.
    // T-101: an optional `gesture` applies the value live (gesture_support::applyChange).
    dispatcher.registerHandler<sc::MixerSetVolume> (
        [] (CommandContext& context, const schema::MixerSetVolumeParams& params)
        {
            auto& edit = context.requireProject().edit();
            const auto volumeDb = static_cast<float> (params.volumeDb);
            schema::MixerSetVolumeResult result;
            if (model::isMasterId (params.trackId))
            {
                gesture_support::applyChange (
                    context, params.gesture, sc::MixerSetVolume::name, "master:volume",
                    [&] { return model::storedValuesUndoRecorder (edit, {model::masterVolumeValue (edit)}); },
                    [&] (model::ChangeMode mode) { model::setMasterVolumeDb (edit, volumeDb, mode); });
                result.master = model::toSchemaMaster (edit);
                return result;
            }
            auto& track = requireTrack (edit, params.trackId);
            gesture_support::applyChange (
                context, params.gesture, sc::MixerSetVolume::name, "track:" + params.trackId + ":volume",
                [&] {
                    return model::storedValuesUndoRecorder (edit,
                                                            {model::faderVolumeValue (model::ensureFader (track))});
                },
                [&] (model::ChangeMode mode) { model::setTrackVolumeDb (track, volumeDb, mode); },
                [&] { return createFader (track); });
            result.track = model::toSchemaTrack (track);
            return result;
        });

    dispatcher.registerHandler<sc::MixerSetPan> (
        [] (CommandContext& context, const schema::MixerSetPanParams& params)
        {
            auto& edit = context.requireProject().edit();
            const auto pan = static_cast<float> (params.pan);
            schema::MixerSetPanResult result;
            if (model::isMasterId (params.trackId))
            {
                gesture_support::applyChange (
                    context, params.gesture, sc::MixerSetPan::name, "master:pan",
                    [&]
                    {
                        return model::storedValuesUndoRecorder (
                            edit, {model::faderPanValue (model::ensureFader (edit.getMasterPluginList()))});
                    },
                    [&] (model::ChangeMode mode) { model::setMasterPan (edit, pan, mode); },
                    [&] // the master gets its pan fader on first use (Master.h)
                    {
                        if (model::findFader (edit.getMasterPluginList()) != nullptr)
                            return false;
                        model::ensureFader (edit.getMasterPluginList());
                        return true;
                    });
                result.master = model::toSchemaMaster (edit);
                return result;
            }
            auto& track = requireTrack (edit, params.trackId);
            gesture_support::applyChange (
                context, params.gesture, sc::MixerSetPan::name, "track:" + params.trackId + ":pan", [&]
                { return model::storedValuesUndoRecorder (edit, {model::faderPanValue (model::ensureFader (track))}); },
                [&] (model::ChangeMode mode) { model::setTrackPan (track, pan, mode); },
                [&] { return createFader (track); });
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
