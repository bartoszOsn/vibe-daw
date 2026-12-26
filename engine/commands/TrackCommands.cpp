#include "TrackCommands.h"

#include "ChannelSupport.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/ClipEdits.h"
#include "vibe/model/Devices.h"
#include "vibe/model/Layers.h"
#include "vibe/model/Master.h"
#include "vibe/model/Sends.h"
#include "vibe/model/Sidechain.h"
#include "vibe/model/TrackColours.h"
#include "vibe/model/TrackCopies.h"
#include "vibe/model/TrackInputs.h"
#include "vibe/model/Tracks.h"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace vibe::commands
{
namespace
{
namespace sc = vibe::schema::commands;
using channel_support::requireTrack;

juce::String toJuceString (const std::string& text)
{
    return juce::String::fromUTF8 (text.data(), static_cast<int> (text.size()));
}

CommandFailure invalidParam (const std::string& path, const std::string& reason)
{
    return CommandFailure (ErrorCode::invalidParams, path + ": " + reason, nlohmann::json{{"path", path}});
}

/** invalid_params for trackId "master": the master is not an arrangement track (T-049). */
void rejectMaster (const std::string& trackId, const std::string& reason)
{
    if (model::isMasterId (trackId))
        throw invalidParam ("params.trackId", reason);
}

juce::String requireValidName (const std::string& name, schema::TrackKind kind, const std::string& path)
{
    auto juceName = toJuceString (name);
    if (const auto problem = model::trackNameProblem (juceName, kind))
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

/** The project has room for one more track (or group): limit_exceeded otherwise. */
void requireRoomForTrack (tracktion::Edit& edit)
{
    if (const auto limit = model::maxArrangementTracks (edit); model::displayTracks (edit).size() >= limit)
        throw CommandFailure (ErrorCode::limitExceeded,
                              "The project already has the maximum number of tracks (" + std::to_string (limit) + ")",
                              nlohmann::json{{"what", "tracks"}, {"limit", limit}});
}

/** T-122: the tracks for track.group: at least one, no return tracks, all directly in the same group or in none. */
std::vector<tracktion::Track*> requireGroupMembers (tracktion::Edit& edit, const std::vector<std::string>& trackIds)
{
    if (trackIds.empty())
        throw invalidParam ("params.trackIds", "must list at least one track id");

    std::vector<tracktion::Track*> members;
    for (std::size_t i = 0; i < trackIds.size(); ++i)
    {
        const auto path = "params.trackIds[" + std::to_string (i) + "]";
        if (model::isMasterId (trackIds[i]))
            throw invalidParam (path, "the master cannot be in a group");
        auto& track = requireTrack (edit, trackIds[i], path);
        if (model::trackKind (track) == schema::TrackKind::return_)
            throw invalidParam (path,
                                "track \"" + trackIds[i] + "\" is a return track; return tracks cannot be grouped");
        if (!members.empty() && model::parentGroup (track) != model::parentGroup (*members.front()))
            throw invalidParam (path, "track \"" + trackIds[i] + "\" is not in the same group as track \"" +
                                          trackIds.front() +
                                          "\"; the tracks must all have the same parentId (or all have none)");
        if (std::find (members.begin(), members.end(), &track) == members.end())
            members.push_back (&track);
    }
    return members;
}

/** T-123: the group for track.move's parentId (nullptr for null = no group). */
tracktion::FolderTrack* requireMoveTarget (tracktion::Edit& edit, tracktion::Track& track,
                                           const std::optional<std::string>& parentId)
{
    constexpr auto path = "params.parentId";
    if (!parentId)
        return nullptr;
    if (model::isMasterId (*parentId))
        throw invalidParam (path, "the master is not a group (give null for no group)");
    auto* group = dynamic_cast<tracktion::FolderTrack*> (&requireTrack (edit, *parentId, path));
    if (group == nullptr)
        throw invalidParam (path, "track \"" + *parentId + "\" is not a group");
    // Returns receive from tracks of any group: one inside a group that sends to it would be a feedback loop.
    if (model::trackKind (track) == schema::TrackKind::return_)
        throw invalidParam (path, "a return track cannot be in a group");
    if (group == &track || group->isAChildOf (track))
        throw invalidParam (path, "a group cannot be moved into itself or a group inside it");
    // T-136: the group would get the signal of a device that listens to it.
    if (model::signalReaches (group, &track))
        throw invalidParam (path, "\"" + group->getName().toStdString() +
                                      "\" is the sidechain source of a device on the moved track (or on one that feeds "
                                      "it), so this would be a feedback loop; remove the sidechain first "
                                      "(device.setSidechain)");
    return group;
}

/** Added to track.move's index errors when no parentId was given. */
constexpr auto parentIdHint = "; without parentId the track stays in the group it is in (or in none)";

/** T-124: the tracks for track.duplicate, without those in a listed group (model::outermostTracks). */
std::vector<tracktion::Track*> requireTracksToCopy (tracktion::Edit& edit, const std::vector<std::string>& trackIds)
{
    if (trackIds.empty())
        throw invalidParam ("params.trackIds", "must list at least one track id");
    std::vector<tracktion::Track*> tracks;
    for (std::size_t i = 0; i < trackIds.size(); ++i)
    {
        const auto path = "params.trackIds[" + std::to_string (i) + "]";
        if (model::isMasterId (trackIds[i]))
            throw invalidParam (path, "the master cannot be copied");
        tracks.push_back (&requireTrack (edit, trackIds[i], path));
    }
    return model::outermostTracks (edit, tracks);
}

/** T-071: the arrangement track for track.setInput/setMonitor/setArmed: not the master, a return track or a group. */
tracktion::AudioTrack& requireInputTrack (tracktion::Edit& edit, const std::string& trackId, const std::string& what,
                                          const std::string& path = "params.trackId")
{
    if (model::isMasterId (trackId))
        throw invalidParam (path, "the master has no " + what);
    auto& found = requireTrack (edit, trackId, path);
    auto* track = dynamic_cast<tracktion::AudioTrack*> (&found);
    if (track == nullptr)
        throw invalidParam (path, "a group has no " + what);
    if (model::trackKind (*track) == schema::TrackKind::return_)
        throw invalidParam (path, "a return track has no " + what);
    return *track;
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
            const auto trackCount = model::displayTracks (edit).size();
            requireRoomForTrack (edit);
            if (params.kind == schema::TrackKind::group)
                throw invalidParam ("params.kind", "a group is made of existing tracks; use track.group");

            const auto name = params.name ? requireValidName (*params.name, params.kind, "params.name")
                                          : model::defaultTrackName (edit, params.kind);
            const auto index = params.index ? requireIndex (*params.index, trackCount, "params.index") : trackCount;
            if (params.kind == schema::TrackKind::return_ && model::groupAt (edit, index) != nullptr)
                throw invalidParam ("params.index", "is inside a group; return tracks cannot be in a group");

            const auto track = model::insertTrack (edit, params.kind, name, index);
            return schema::TrackCreateResult{model::toSchemaTrack (*track)};
        });

    dispatcher.registerHandler<sc::TrackDelete> (
        [] (CommandContext& context, const schema::TrackDeleteParams& params)
        {
            auto& edit = context.requireProject().edit();
            rejectMaster (params.trackId, "the master cannot be deleted");
            model::deleteTrack (edit, requireTrack (edit, params.trackId));
            return schema::TrackDeleteResult{params.trackId};
        });

    dispatcher.registerHandler<sc::TrackRename> (
        [] (CommandContext& context, const schema::TrackRenameParams& params)
        {
            rejectMaster (params.trackId, "the master cannot be renamed");
            auto& edit = context.requireProject().edit();
            auto& track = requireTrack (edit, params.trackId);
            const auto name = requireValidName (params.name, model::trackKind (track), "params.name");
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
            auto* group =
                params.parentId ? requireMoveTarget (edit, track, *params.parentId) : model::parentGroup (track);
            const auto notMoved = model::displayTracks (edit).size() - model::trackWithContents (track).size();
            const auto index = requireIndex (params.index, notMoved, "params.index");
            if (const auto problem = model::trackMoveProblem (edit, track, group, index))
                throw invalidParam ("params.index", *problem + (params.parentId ? "" : parentIdHint));
            model::moveTrack (edit, track, group, index);
            return schema::TrackMoveResult{model::trackList (edit)};
        });

    // T-122: groups (Tracks.h).
    dispatcher.registerHandler<sc::TrackGroup> (
        [] (CommandContext& context, const schema::TrackGroupParams& params)
        {
            auto& edit = context.requireProject().edit();
            const auto members = requireGroupMembers (edit, params.trackIds);
            requireRoomForTrack (edit);
            const auto name = params.name ? requireValidName (*params.name, schema::TrackKind::group, "params.name")
                                          : model::defaultTrackName (edit, schema::TrackKind::group);
            const auto group = model::groupTracks (edit, members, name);
            return schema::TrackGroupResult{model::toSchemaTrack (*group), model::trackList (edit)};
        });

    dispatcher.registerHandler<sc::TrackUngroup> (
        [] (CommandContext& context, const schema::TrackUngroupParams& params)
        {
            auto& edit = context.requireProject().edit();
            rejectMaster (params.trackId, "the master is not a group");
            auto* group = dynamic_cast<tracktion::FolderTrack*> (&requireTrack (edit, params.trackId));
            if (group == nullptr)
                throw invalidParam ("params.trackId", "track \"" + params.trackId + "\" is not a group");
            model::ungroupTracks (edit, *group);
            return schema::TrackUngroupResult{model::trackList (edit)};
        });

    // T-124: copies (TrackCopies.h) and colour (TrackColours.h).
    dispatcher.registerHandler<sc::TrackDuplicate> (
        [] (CommandContext& context, const schema::TrackDuplicateParams& params)
        {
            auto& edit = context.requireProject().edit();
            const auto sources = requireTracksToCopy (edit, params.trackIds);
            const auto copied = model::withGroupContents (edit, sources);
            const auto count = static_cast<int> (copied.size());
            if (const auto limit = model::maxArrangementTracks (edit);
                model::displayTracks (edit).size() + count > limit)
                throw CommandFailure (ErrorCode::limitExceeded,
                                      "The project has no room for " + std::to_string (count) +
                                          " more tracks (at most " + std::to_string (limit) + ")",
                                      nlohmann::json{{"what", "tracks"}, {"limit", limit}});
            int layers = 0; // T-138
            for (const auto* track : copied)
                layers += static_cast<int> (model::allLayers (*track).size());
            if (layers > 0 && model::layerCount (edit) + layers > model::maxLayersPerProject)
                throw CommandFailure (ErrorCode::limitExceeded,
                                      "The project has no room for " + std::to_string (layers) +
                                          " more layers (at most " + std::to_string (model::maxLayersPerProject) + ")",
                                      nlohmann::json{{"what", "layers"}, {"limit", model::maxLayersPerProject}});

            const auto copies = model::duplicateTracks (edit, sources);
            schema::TrackDuplicateResult result;
            for (const auto* copy : model::withGroupContents (edit, copies))
                result.tracks.push_back (model::toSchemaTrack (*copy));
            return result;
        });

    dispatcher.registerHandler<sc::TrackSetColor> (
        [] (CommandContext& context, const schema::TrackSetColorParams& params)
        {
            rejectMaster (params.trackId, "the master has no color");
            auto& track = requireTrack (context.requireProject().edit(), params.trackId);
            const auto colour = model::parseClipColour (params.color);
            if (!colour)
                throw invalidParam ("params.color", "must be \"#RRGGBB\" (hex digits)");
            model::setTrackColour (track, *colour);
            return schema::TrackSetColorResult{model::toSchemaTrack (track)};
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
            if (params.trackId.has_value() == params.trackIds.has_value())
                throw invalidParam ("params.trackId", "give either trackId or trackIds");
            const auto ids = params.trackId ? std::vector<std::string>{*params.trackId} : *params.trackIds;
            if (ids.empty())
                throw invalidParam ("params.trackIds", "must list at least one track id");

            // T-124: all tracks are checked before the first one changes (there is no undo to roll back).
            std::vector<tracktion::AudioTrack*> tracks;
            for (std::size_t i = 0; i < ids.size(); ++i)
            {
                const auto path = params.trackId ? "params.trackId" : "params.trackIds[" + std::to_string (i) + "]";
                auto& track = requireInputTrack (project.edit(), ids[i], "arm", path);
                if (params.armed && model::trackInput (track).isNone())
                    throw invalidParam (params.trackId ? "params.armed" : path,
                                        "the track has no input; choose one with track.setInput first");
                if (std::find (tracks.begin(), tracks.end(), &track) == tracks.end())
                    tracks.push_back (&track);
            }
            for (auto* track : tracks)
                model::setTrackArmed (*track, params.armed);
            project.inputs().apply();

            schema::TrackSetArmedResult result;
            if (params.trackId)
                result.track = model::toSchemaTrack (*tracks.front());
            else
            {
                result.tracks.emplace();
                for (const auto* track : tracks)
                    result.tracks->push_back (model::toSchemaTrack (*track));
            }
            return result;
        });
}
} // namespace vibe::commands
