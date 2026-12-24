#include "LiveNoteCommands.h"

#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/Devices.h"
#include "vibe/model/LiveNotes.h"
#include "vibe/model/Master.h"
#include "vibe/model/Tracks.h"

#include <cstdint>
#include <optional>
#include <string>

namespace vibe::commands
{
namespace
{
namespace sc = vibe::schema::commands;

constexpr std::int64_t defaultVelocity = 100;
constexpr double defaultPlaySeconds = 0.5;

CommandFailure noInstrument (const std::string& reason)
{
    return {ErrorCode::invalidParams, "params.trackId: " + reason, nlohmann::json{{"path", "params.trackId"}}};
}

/** The track of a live note: an arrangement track with an instrument, not a group (T-122) or the master. */
tracktion::AudioTrack& requireInstrumentTrack (tracktion::Edit& edit, const std::string& trackId)
{
    if (model::isMasterId (trackId))
        throw noInstrument ("the master has no instrument to play (use a MIDI track)");
    auto* found = model::findTrack (edit, trackId);
    if (found == nullptr)
        throw CommandFailure (ErrorCode::trackNotFound, "No track with id \"" + trackId + "\"",
                              nlohmann::json{{"trackId", trackId}});
    auto* track = dynamic_cast<tracktion::AudioTrack*> (found);
    if (track == nullptr)
        throw noInstrument ("track \"" + trackId + "\" is a group; a group has no instrument (use one of its tracks)");
    if (model::findInstrument (*track) == nullptr)
        throw noInstrument ("the track has no instrument to play (add one with device.addInstrument)");
    return *track;
}

void startNote (CommandContext& context, const std::string& trackId, std::int64_t pitch,
                std::optional<std::int64_t> velocity, model::LiveNotes::Kind kind, double seconds)
{
    auto& project = context.requireProject();
    auto& track = requireInstrumentTrack (project.edit(), trackId);
    if (!project.liveNotes().start (track, static_cast<int> (pitch),
                                    static_cast<int> (velocity.value_or (defaultVelocity)), context.caller(), kind,
                                    seconds))
        throw CommandFailure (ErrorCode::notSupported, "No audio device is open to play the note on",
                              nlohmann::json{{"reason", "no_audio_device"}});
}
} // namespace

void registerLiveNoteCommands (CommandDispatcher& dispatcher)
{
    dispatcher.registerHandler<sc::TrackNoteOn> (
        [] (CommandContext& context, const schema::TrackNoteOnParams& params)
        {
            startNote (context, params.trackId, params.pitch, params.velocity, model::LiveNotes::Kind::held,
                       model::LiveNotes::maxSeconds);
            return schema::TrackNoteOnResult{model::LiveNotes::maxSeconds};
        });

    dispatcher.registerHandler<sc::TrackNoteOff> (
        [] (CommandContext& context, const schema::TrackNoteOffParams& params)
        {
            return schema::TrackNoteOffResult{context.requireProject().liveNotes().stop (
                params.trackId, static_cast<int> (params.pitch), context.caller())};
        });

    dispatcher.registerHandler<sc::TrackPlayNote> (
        [] (CommandContext& context, const schema::TrackPlayNoteParams& params)
        {
            const auto seconds = params.seconds.value_or (defaultPlaySeconds);
            startNote (context, params.trackId, params.pitch, params.velocity, model::LiveNotes::Kind::fixedLength,
                       seconds);
            return schema::TrackPlayNoteResult{seconds};
        });
}
} // namespace vibe::commands
