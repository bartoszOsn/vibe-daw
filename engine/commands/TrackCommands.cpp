#include "TrackCommands.h"

#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/Devices.h"
#include "vibe/model/Master.h"
#include "vibe/model/Sends.h"
#include "vibe/model/TrackInputs.h"
#include "vibe/model/Tracks.h"

#include <algorithm>
#include <cstdint>
#include <string>

namespace vibe::commands
{
namespace
{
namespace sc = vibe::schema::commands;

juce::String toJuceString (const std::string& text)
{
    return juce::String::fromUTF8 (text.data(), static_cast<int> (text.size()));
}

CommandFailure invalidParam (const std::string& path, const std::string& reason)
{
    return CommandFailure (ErrorCode::invalidParams, path + ": " + reason, nlohmann::json{{"path", path}});
}

tracktion::AudioTrack& requireTrack (tracktion::Edit& edit, const std::string& trackId)
{
    if (auto* track = model::findTrack (edit, trackId))
        return *track;

    throw CommandFailure (ErrorCode::trackNotFound, "No track with id \"" + trackId + "\"",
                          nlohmann::json{{"trackId", trackId}});
}

/** invalid_params for trackId "master": the master is not an arrangement track (T-049). */
void rejectMaster (const std::string& trackId, const std::string& reason)
{
    if (model::isMasterId (trackId))
        throw invalidParam ("params.trackId", reason);
}

juce::String requireValidName (const std::string& name, const std::string& path)
{
    auto juceName = toJuceString (name);
    if (const auto problem = model::trackNameProblem (juceName))
        throw invalidParam (path, *problem);
    return juceName;
}

/** Checks 0 <= index <= maxIndex (the schema already guarantees index >= 0). */
int requireIndex (std::int64_t index, int maxIndex, const std::string& path)
{
    if (index < 0 || index > maxIndex)
        throw invalidParam (path, "must be between 0 and " + std::to_string (maxIndex) + " (got " +
                                      std::to_string (index) + ")");
    return static_cast<int> (index);
}

/** T-071: the arrangement track for track.setInput/setMonitor/setArmed: not the master, not a return track. */
tracktion::AudioTrack& requireInputTrack (tracktion::Edit& edit, const std::string& trackId, const std::string& what)
{
    rejectMaster (trackId, "the master has no " + what);
    auto& track = requireTrack (edit, trackId);
    if (model::trackKind (track) == schema::TrackKind::return_)
        throw invalidParam ("params.trackId", "a return track has no " + what);
    return track;
}

/** Validates the track.setInput params against the track kind and the devices there are now. */
model::TrackInputChoice requireInputChoice (tracktion::Engine& engine, const tracktion::AudioTrack& track,
                                            const schema::TrackSetInputParams& params)
{
    model::TrackInputChoice choice;
    const auto kind = model::trackKind (track);
    if (params.audioChannels && params.midiInput)
        throw invalidParam ("params.midiInput", "give either audioChannels or midiInput, not both");

    if (params.audioChannels && !params.audioChannels->empty())
    {
        if (kind != schema::TrackKind::audio)
            throw invalidParam ("params.audioChannels", "only audio tracks take audio input channels (use midiInput)");
        const auto choices = model::audioInputChoices (engine);
        if (std::find (choices.begin(), choices.end(), *params.audioChannels) == choices.end())
        {
            const std::string reason = choices.empty()
                                           ? "the open audio device has no input channels (see audio.getDevices)"
                                           : "must be one input channel or a stereo pair of the open audio device (see "
                                             "audio.getDevices current.inputChannels)";
            throw CommandFailure (ErrorCode::invalidParams, "params.audioChannels: " + reason,
                                  nlohmann::json{{"path", "params.audioChannels"}, {"supported", choices}});
        }
        choice.audioChannels = *params.audioChannels;
    }
    else if (params.midiInput)
    {
        if (kind != schema::TrackKind::midi)
            throw invalidParam ("params.midiInput", "only MIDI tracks take a MIDI input (use audioChannels)");
        const auto choices = model::midiInputChoices (engine);
        if (std::find (choices.begin(), choices.end(), *params.midiInput) == choices.end())
            throw CommandFailure (ErrorCode::invalidParams,
                                  "params.midiInput: no MIDI input has the id \"" + *params.midiInput +
                                      "\" (see midi.listInputs, or use \"all_midi_in\")",
                                  nlohmann::json{{"path", "params.midiInput"}, {"supported", choices}});
        choice.midiInput = *params.midiInput;
    }
    return choice;
}
} // namespace

void registerTrackCommands (CommandDispatcher& dispatcher)
{
    dispatcher.registerHandler<sc::TrackCreate> (
        [] (CommandContext& context, const schema::TrackCreateParams& params)
        {
            auto& edit = context.requireProject().edit();
            const auto trackCount = model::arrangementTracks (edit).size();

            if (const auto limit = model::maxArrangementTracks (edit); trackCount >= limit)
                throw CommandFailure (ErrorCode::limitExceeded,
                                      "The project already has the maximum number of tracks (" +
                                          std::to_string (limit) + ")",
                                      nlohmann::json{{"what", "tracks"}, {"limit", limit}});

            const auto name = params.name ? requireValidName (*params.name, "params.name")
                                          : model::defaultTrackName (edit, params.kind);
            const auto index = params.index ? requireIndex (*params.index, trackCount, "params.index") : trackCount;

            const auto track = model::insertTrack (edit, params.kind, name, index);
            return schema::TrackCreateResult{model::toSchemaTrack (*track)};
        });

    dispatcher.registerHandler<sc::TrackDelete> (
        [] (CommandContext& context, const schema::TrackDeleteParams& params)
        {
            auto& edit = context.requireProject().edit();
            rejectMaster (params.trackId, "the master cannot be deleted");
            const tracktion::AudioTrack::Ptr track = &requireTrack (edit, params.trackId); // alive until done
            // ADR-063: a hosted plugin's tree may hold older state than the plugin (state chunks are written only
            // on flushes). Store the current state outside undo first, so undoing the deletion brings the plugins
            // back as they are now.
            for (auto* plugin : track->pluginList)
                model::storePluginStateOutsideUndo (*plugin);
            // T-048: a deleted return track takes the sends to it along (in the same undo step).
            if (const auto bus = model::returnBusNumber (*track); bus >= 0)
                model::removeSendsTo (edit, bus);
            edit.deleteTrack (track.get());
            return schema::TrackDeleteResult{params.trackId};
        });

    dispatcher.registerHandler<sc::TrackRename> (
        [] (CommandContext& context, const schema::TrackRenameParams& params)
        {
            rejectMaster (params.trackId, "the master cannot be renamed");
            const auto name = requireValidName (params.name, "params.name");
            auto& edit = context.requireProject().edit();
            auto& track = requireTrack (edit, params.trackId);
            track.setName (name);
            return schema::TrackRenameResult{model::toSchemaTrack (track)};
        });

    dispatcher.registerHandler<sc::TrackList> (
        [] (CommandContext& context, const schema::TrackListParams&)
        { return schema::TrackListResult{model::trackList (context.requireProject().edit())}; });

    dispatcher.registerHandler<sc::TrackMove> (
        [] (CommandContext& context, const schema::TrackMoveParams& params)
        {
            auto& edit = context.requireProject().edit();
            rejectMaster (params.trackId, "the master cannot be moved (it is not in the track list)");
            auto& track = requireTrack (edit, params.trackId);
            const auto trackCount = model::arrangementTracks (edit).size();
            model::moveTrack (edit, track, requireIndex (params.index, trackCount - 1, "params.index"));
            return schema::TrackMoveResult{model::trackList (edit)};
        });

    // T-071: track inputs, monitoring and arm (TrackInputs.h).
    dispatcher.registerHandler<sc::TrackSetInput> (
        [] (CommandContext& context, const schema::TrackSetInputParams& params)
        {
            auto& project = context.requireProject();
            auto& track = requireInputTrack (project.edit(), params.trackId, "input");
            const auto choice = requireInputChoice (context.engine(), track, params);
            if (choice != model::trackInput (track))
            {
                model::setTrackInput (track, choice);
                if (choice.isNone())
                    model::setTrackArmed (track, false); // as Ableton Live: "No input" cannot be armed
            }
            project.inputs().apply();
            return schema::TrackSetInputResult{model::toSchemaTrack (track)};
        });

    dispatcher.registerHandler<sc::TrackSetMonitor> (
        [] (CommandContext& context, const schema::TrackSetMonitorParams& params)
        {
            auto& project = context.requireProject();
            auto& track = requireInputTrack (project.edit(), params.trackId, "input monitoring");
            model::setTrackMonitor (track, params.monitor);
            project.inputs().apply();
            return schema::TrackSetMonitorResult{model::toSchemaTrack (track)};
        });

    dispatcher.registerHandler<sc::TrackSetArmed> (
        [] (CommandContext& context, const schema::TrackSetArmedParams& params)
        {
            auto& project = context.requireProject();
            auto& track = requireInputTrack (project.edit(), params.trackId, "arm");
            if (params.armed && model::trackInput (track).isNone())
                throw invalidParam ("params.armed", "the track has no input; choose one with track.setInput first");
            model::setTrackArmed (track, params.armed);
            project.inputs().apply();
            return schema::TrackSetArmedResult{model::toSchemaTrack (track)};
        });
}
} // namespace vibe::commands
