#include "MixerCommands.h"

#include "ChannelSupport.h"
#include "GestureSupport.h"

#include "vibe/EngineHost.h"
#include "vibe/audio/InstrumentLayers.h"
#include "vibe/audio/TrackFader.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/Layers.h"
#include "vibe/model/Master.h"
#include "vibe/model/Meters.h"
#include "vibe/model/Mixer.h"
#include "vibe/model/Tracks.h"

#include <algorithm>
#include <map>
#include <string>
#include <vector>

namespace vibe::commands
{
namespace
{
namespace sc = vibe::schema::commands;
using channel_support::requireChannel;

/** Sets `track`, or for a layer (T-138) `layer`, of a result. */
template <typename Result>
void reportChannel (Result& result, tracktion::Track& channel)
{
    if (audio::isInstrumentLayer (channel))
        result.layer = model::toSchemaLayer (channel);
    else
        result.track = model::toSchemaTrack (channel);
}

/** A track or layer (not the master) for track.setMute / track.setSolo; the master has neither (invalid_params). */
tracktion::Track& requireNonMasterChannel (tracktion::Edit& edit, const std::string& trackId, const std::string& what)
{
    if (model::isMasterId (trackId))
        throw CommandFailure (ErrorCode::invalidParams, "params.trackId: the master has no " + what,
                              nlohmann::json{{"path", "params.trackId"}});
    return requireChannel (edit, trackId);
}

/** T-101: adds the fader of a track that has none (projects from before T-047); true if it did. */
bool createFader (tracktion::Track& track)
{
    if (model::findFader (track) != nullptr)
        return false;
    model::ensureFader (track);
    return true;
}

/** T-124: a track, group, return track or layer, or the master (`track` is nullptr), whose fader mixer.adjust moves. */
struct Channel
{
    std::string id;
    tracktion::Track* track = nullptr;

    [[nodiscard]] tracktion::PluginList& plugins (tracktion::Edit& edit) const
    {
        return track != nullptr ? track->pluginList : edit.getMasterPluginList();
    }
    [[nodiscard]] float volumeDb (tracktion::Edit& edit) const
    {
        return track != nullptr ? model::trackVolumeDb (*track) : model::masterVolumeDb (edit);
    }
    [[nodiscard]] float pan (tracktion::Edit& edit) const
    {
        return track != nullptr ? model::trackPan (*track) : model::masterPan (edit);
    }
    void setVolumeDb (tracktion::Edit& edit, float volumeDb, model::ChangeMode mode) const
    {
        if (track != nullptr)
            model::setTrackVolumeDb (*track, volumeDb, mode);
        else
            model::setMasterVolumeDb (edit, volumeDb, mode);
    }
    void setPan (tracktion::Edit& edit, float pan, model::ChangeMode mode) const
    {
        if (track != nullptr)
            model::setTrackPan (*track, pan, mode);
        else
            model::setMasterPan (edit, pan, mode);
    }
};

/** T-124: mixer.adjust. A gesture adds the change of each call to the values from before its first call
    (OpenGesture::startValues), so a fader that reaches a limit and comes back keeps its distance to the others. */
schema::MixerAdjustResult adjustMixer (CommandContext& context, const schema::MixerAdjustParams& params)
{
    auto& edit = context.requireProject().edit();
    const auto invalid = [] (const std::string& path, const std::string& reason)
    { return CommandFailure (ErrorCode::invalidParams, path + ": " + reason, nlohmann::json{{"path", path}}); };
    if (params.trackIds.empty())
        throw invalid ("params.trackIds", "must list at least one track id");
    if (!params.volumeDeltaDb && !params.panDelta)
        throw invalid ("params.volumeDeltaDb", "give volumeDeltaDb, panDelta or both");

    std::vector<std::string> ids; // without repeats
    for (const auto& id : params.trackIds)
        if (std::find (ids.begin(), ids.end(), id) == ids.end())
            ids.push_back (id);
    auto sortedIds = ids; // the calls of a gesture may list them in any order
    std::sort (sortedIds.begin(), sortedIds.end());
    std::string target =
        std::string ("adjust") + (params.volumeDeltaDb ? ":volume" : "") + (params.panDelta ? ":pan" : "");
    for (const auto& id : sortedIds)
        target += ":" + id;

    // The start of the gesture this call belongs to, also if the engine closed it meanwhile because it was idle.
    auto& gestures = context.gestures();
    const std::map<std::string, double>* begun = nullptr;
    if (params.gesture)
    {
        if (const auto* open = gestures.find (context.caller(), params.gesture->id))
            begun = open->target == target ? &open->startValues : nullptr;
        else if (params.gesture->phase != schema::GesturePhase::begin)
            begun = gestures.keptStartValues (context.caller(), params.gesture->id, target);
    }

    std::vector<Channel> channels;
    for (const auto& id : ids)
    {
        if (model::isMasterId (id))
            channels.push_back ({id, nullptr});
        else if (auto* track = model::findChannel (edit, id))
            channels.push_back ({id, track});
        else if (begun == nullptr) // a track that was deleted during the gesture is left out
            (void)requireChannel (edit, id);
    }

    const auto volumeKey = [] (const Channel& channel) { return channel.id + ":volume"; };
    const std::string masterPositionKey = "master:position"; // the stored value of the master volume
    const auto panKey = [] (const Channel& channel) { return channel.id + ":pan"; };
    std::map<std::string, double> starts;
    if (begun != nullptr)
        starts = *begun;
    else
        for (const auto& channel : channels)
        {
            starts[volumeKey (channel)] = channel.volumeDb (edit);
            starts[panKey (channel)] = channel.pan (edit);
            if (channel.track == nullptr)
                starts[masterPositionKey] = model::readStoredValue (edit, model::masterVolumeValue (edit));
        }

    // The master's volume is not in a fader of ours (Master.h).
    const auto needsFader = [&] (const Channel& channel) { return channel.track != nullptr || params.panDelta; };
    const auto storedValues = [&]
    {
        std::vector<model::StoredValue> values;
        for (const auto& channel : channels)
        {
            if (params.volumeDeltaDb)
                values.push_back (channel.track != nullptr
                                      ? model::faderVolumeValue (model::ensureFader (channel.plugins (edit)))
                                      : model::masterVolumeValue (edit));
            if (params.panDelta)
                values.push_back (model::faderPanValue (model::ensureFader (channel.plugins (edit))));
        }
        return values;
    };

    gesture_support::applyChange (
        context, params.gesture, sc::MixerAdjust::name, target,
        [&] { return model::storedValuesUndoRecorder (edit, storedValues()); },
        [&] (model::ChangeMode mode)
        {
            for (const auto& channel : channels)
            {
                if (params.volumeDeltaDb)
                {
                    const auto start = starts.at (volumeKey (channel));
                    const auto volumeDb = static_cast<float> (std::clamp (
                        start + *params.volumeDeltaDb, static_cast<double> (audio::TrackFaderPlugin::minVolumeDb),
                        static_cast<double> (audio::TrackFaderPlugin::maxVolumeDb)));
                    // The master's stored fader position does not always survive the way to dB and back, which would
                    // leave an undo step that changes nothing.
                    if (channel.track == nullptr && juce::exactlyEqual (volumeDb, static_cast<float> (start)))
                        model::writeStoredValue (edit, model::masterVolumeValue (edit), starts.at (masterPositionKey),
                                                 model::undoManagerFor (edit, mode));
                    else
                        channel.setVolumeDb (edit, volumeDb, mode);
                }
                if (params.panDelta)
                    channel.setPan (
                        edit,
                        static_cast<float> (std::clamp (starts.at (panKey (channel)) + *params.panDelta, -1.0, 1.0)),
                        mode);
            }
        },
        [&]
        {
            const bool missing =
                std::any_of (channels.begin(), channels.end(), [&] (const Channel& channel)
                             { return needsFader (channel) && model::findFader (channel.plugins (edit)) == nullptr; });
            if (missing)
            {
                // Adds the missing faders. The step covers the values of all of them, so what other open gestures
                // changed so far has to be a step before it.
                gesture_support::splitOpenGestures (context, sc::MixerAdjust::name);
                model::coverStoredValues (edit, storedValues());
            }
            return missing;
        });

    if (params.gesture)
    {
        if (auto* open = gestures.find (context.caller(), params.gesture->id))
            open->startValues = std::move (starts);
        gestures.forgetStartValues (context.caller(), params.gesture->id); // open again, or ended
    }

    schema::MixerAdjustResult result;
    for (const auto& channel : channels)
    {
        schema::MixerLevel level;
        level.trackId = channel.id;
        // Not toSchemaTrack: that also describes the clips and devices, and a drag calls this about 30 times a second.
        level.volumeDb = model::reportedMixerValue (channel.volumeDb (edit));
        level.pan = model::reportedMixerValue (channel.pan (edit));
        result.levels.push_back (std::move (level));
    }
    return result;
}
} // namespace

void registerMixerCommands (CommandDispatcher& dispatcher)
{
    // The schema bounds the values (volumeDb -100..6, pan -1..1); setting the current value records nothing.
    // trackId "master" changes the master (T-049); the result then has `master` instead of `track`,
    // and for a layer `layer` (T-138).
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
            auto& track = requireChannel (edit, params.trackId);
            gesture_support::applyChange (
                context, params.gesture, sc::MixerSetVolume::name, "track:" + params.trackId + ":volume",
                [&] {
                    return model::storedValuesUndoRecorder (edit,
                                                            {model::faderVolumeValue (model::ensureFader (track))});
                },
                [&] (model::ChangeMode mode) { model::setTrackVolumeDb (track, volumeDb, mode); },
                [&] { return createFader (track); });
            reportChannel (result, track);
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
            auto& track = requireChannel (edit, params.trackId);
            gesture_support::applyChange (
                context, params.gesture, sc::MixerSetPan::name, "track:" + params.trackId + ":pan", [&]
                { return model::storedValuesUndoRecorder (edit, {model::faderPanValue (model::ensureFader (track))}); },
                [&] (model::ChangeMode mode) { model::setTrackPan (track, pan, mode); },
                [&] { return createFader (track); });
            reportChannel (result, track);
            return result;
        });

    dispatcher.registerHandler<sc::MixerAdjust> (adjustMixer);

    dispatcher.registerHandler<sc::TrackSetMute> (
        [] (CommandContext& context, const schema::TrackSetMuteParams& params)
        {
            auto& track = requireNonMasterChannel (context.requireProject().edit(), params.trackId, "mute");
            model::setTrackMuted (track, params.muted);
            schema::TrackSetMuteResult result;
            reportChannel (result, track);
            return result;
        });

    dispatcher.registerHandler<sc::TrackSetSolo> (
        [] (CommandContext& context, const schema::TrackSetSoloParams& params)
        {
            auto& track = requireNonMasterChannel (context.requireProject().edit(), params.trackId, "solo");
            model::setTrackSoloed (track, params.soloed);
            schema::TrackSetSoloResult result;
            reportChannel (result, track);
            return result;
        });

    // T-050: level meters (read-only; only loads the meters' atomics).
    dispatcher.registerHandler<sc::MixerGetMeters> (
        [] (CommandContext& context, const schema::MixerGetMetersParams&)
        { return model::readMeters (context.requireProject().edit(), masterOutputMeter (context.engine())); });
}
} // namespace vibe::commands
