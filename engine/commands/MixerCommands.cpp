#include "MixerCommands.h"

#include "vibe/commands/CommandDispatcher.h"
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
} // namespace

void registerMixerCommands (CommandDispatcher& dispatcher)
{
    // The schema bounds the values (volumeDb -100..6, pan -1..1); setting the current value records nothing.
    dispatcher.registerHandler<sc::MixerSetVolume> (
        [] (CommandContext& context, const schema::MixerSetVolumeParams& params)
        {
            auto& track = requireTrack (context.requireProject().edit(), params.trackId);
            model::setTrackVolumeDb (track, static_cast<float> (params.volumeDb));
            return schema::MixerSetVolumeResult{model::toSchemaTrack (track)};
        });

    dispatcher.registerHandler<sc::MixerSetPan> (
        [] (CommandContext& context, const schema::MixerSetPanParams& params)
        {
            auto& track = requireTrack (context.requireProject().edit(), params.trackId);
            model::setTrackPan (track, static_cast<float> (params.pan));
            return schema::MixerSetPanResult{model::toSchemaTrack (track)};
        });

    dispatcher.registerHandler<sc::TrackSetMute> (
        [] (CommandContext& context, const schema::TrackSetMuteParams& params)
        {
            auto& track = requireTrack (context.requireProject().edit(), params.trackId);
            model::setTrackMuted (track, params.muted);
            return schema::TrackSetMuteResult{model::toSchemaTrack (track)};
        });

    dispatcher.registerHandler<sc::TrackSetSolo> (
        [] (CommandContext& context, const schema::TrackSetSoloParams& params)
        {
            auto& track = requireTrack (context.requireProject().edit(), params.trackId);
            model::setTrackSoloed (track, params.soloed);
            return schema::TrackSetSoloResult{model::toSchemaTrack (track)};
        });
}
} // namespace vibe::commands
