#include "TransportCommands.h"

#include "BatchReferences.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/Metronome.h"
#include "vibe/model/Recording.h"
#include "vibe/model/Transport.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <string>
#include <string_view>

namespace vibe::commands
{
namespace
{
namespace sc = vibe::schema::commands;

CommandFailure invalidParam (const std::string& path, const std::string& reason)
{
    return CommandFailure (ErrorCode::invalidParams, path + ": " + reason, nlohmann::json{{"path", path}});
}

/** Rejects NaN/infinity (the generated range checks let NaN through) and positions beyond Tracktion's
    maximum Edit length. */
void requireTimelinePosition (tracktion::Edit& edit, double beats, const std::string& path)
{
    if (!std::isfinite (beats))
        throw invalidParam (path, "must be a finite number");

    const auto time = edit.tempoSequence.toTime (tracktion::BeatPosition::fromBeats (beats));
    if (time > tracktion::Edit::getMaximumEditEnd())
        throw invalidParam (path, "is beyond the end of the timeline");
}

schema::TransportState currentState (model::Project& project)
{
    return currentTransportState (project);
}
} // namespace

schema::TransportState currentTransportState (model::Project& project)
{
    project.playback().keepPlaying();
    auto state = model::transportStateOf (project.edit());
    state.ab = model::abComparisonOf (project.versionLinks());
    state.recording = project.recorder().state(); // T-073
    return state;
}

bool commandEndsRecording (std::string_view command) noexcept
{
    // Sorted. They move the playhead, change the timing or loop, replace the Edit (or its undo state) or rebuild the
    // devices, which would make Tracktion end the recording inside the command's own undo transaction.
    static constexpr std::array<std::string_view, 20> commands{"audio.setDevice",
                                                               "edit.redo",
                                                               "edit.undo",
                                                               "export.audio",
                                                               "midi.setInputController",
                                                               "midi.setInputEnabled",
                                                               "plugins.scan",
                                                               "project.new",
                                                               "project.open",
                                                               "project.render",
                                                               "recovery.restore",
                                                               "transport.pause",
                                                               "transport.setLoop",
                                                               "transport.setPosition",
                                                               "transport.setTempo",
                                                               "transport.setTimeSignature",
                                                               "transport.stop",
                                                               "version.setAB",
                                                               "version.switch",
                                                               "version.toggleAB"};
    return std::binary_search (commands.begin(), commands.end(), command);
}

bool commandEndsRecording (std::string_view command, const nlohmann::json& params, const model::Recorder& recorder)
{
    if (commandEndsRecording (command))
        return true;
    // Deleting a recorded track would lose its take (Tracktion deletes a file without a clip owner): finish it first,
    // so undoing the deletion brings the track back with the take.
    if (command == schema::commands::TrackDelete::name)
    {
        const auto id = params.is_object() ? params.find ("trackId") : params.end();
        if (id == params.end())
            return false;
        // T-212: in a batch this may be the recorded track or a new group around it, so a reference counts as that.
        if (isBatchReference (*id))
            return recorder.isActive();
        return id->is_string() && recorder.isRecordingTrack (id->get<std::string>());
    }
    // A batch ends the take only if one of its commands would (a group drag of clips or mixer edits does not).
    if (command == schema::commands::EditBatch::name)
    {
        const auto list = params.is_object() ? params.find ("commands") : params.end();
        if (list == params.end() || !list->is_array())
            return false; // invalid params: the batch fails without running anything
        // T-123: a batch may move the recorded track into a group and then delete the group.
        const auto contains = [&] (std::string_view method)
        {
            return std::any_of (list->begin(), list->end(),
                                [&] (const nlohmann::json& entry)
                                {
                                    const auto name = entry.is_object() ? entry.find ("method") : entry.end();
                                    return name != entry.end() && name->is_string() &&
                                           name->get_ref<const std::string&>() == method;
                                });
        };
        if (recorder.isActive() && contains (schema::commands::TrackMove::name) &&
            contains (schema::commands::TrackDelete::name))
            return true;
        return std::any_of (list->begin(), list->end(),
                            [&] (const nlohmann::json& entry)
                            {
                                if (!entry.is_object() || !entry.contains ("method") || !entry["method"].is_string())
                                    return false;
                                const auto inner = entry.find ("params");
                                return commandEndsRecording (entry["method"].get<std::string>(),
                                                             inner != entry.end() ? *inner : nlohmann::json::object(),
                                                             recorder);
                            });
    }
    return false;
}

void registerTransportCommands (CommandDispatcher& dispatcher)
{
    dispatcher.registerHandler<sc::TransportGet> ([] (CommandContext& context, const schema::TransportGetParams&)
                                                  { return currentState (context.requireProject()); });

    dispatcher.registerHandler<sc::TransportPlay> (
        [] (CommandContext& context, const schema::TransportPlayParams&)
        {
            auto& project = context.requireProject();
            project.playback().play();
            return currentState (project);
        });

    // T-073: the take itself is finished by the dispatcher before this runs (commandEndsRecording).
    dispatcher.registerHandler<sc::TransportRecord> (
        [] (CommandContext& context, const schema::TransportRecordParams&)
        {
            auto& project = context.requireProject();
            if (const auto failure = project.recorder().start())
            {
                const auto reason = failure->reason == model::RecordRefusal::loopEnabled    ? "loop"
                                    : failure->reason == model::RecordRefusal::nothingArmed ? "nothing_armed"
                                                                                            : "not_started";
                throw CommandFailure (ErrorCode::notSupported, failure->message, nlohmann::json{{"reason", reason}});
            }
            return currentState (project);
        });

    // T-189: like transport.stop, a take is finished by the dispatcher first.
    dispatcher.registerHandler<sc::TransportPause> (
        [] (CommandContext& context, const schema::TransportPauseParams&)
        {
            auto& project = context.requireProject();
            project.playback().stop();
            return currentState (project);
        });

    dispatcher.registerHandler<sc::TransportStop> (
        [] (CommandContext& context, const schema::TransportStopParams&)
        {
            auto& project = context.requireProject();
            project.playback().stopAndReturn (context.recordingFinishedForCommand());
            return currentState (project);
        });

    dispatcher.registerHandler<sc::TransportSetPosition> (
        [] (CommandContext& context, const schema::TransportSetPositionParams& params)
        {
            auto& project = context.requireProject();
            requireTimelinePosition (project.edit(), params.position, "params.position");
            model::setPlayheadBeats (project.edit(), params.position);
            return currentState (project);
        });

    dispatcher.registerHandler<sc::TransportSetTempo> (
        [] (CommandContext& context, const schema::TransportSetTempoParams& params)
        {
            if (!std::isfinite (params.tempoBpm))
                throw invalidParam ("params.tempoBpm", "must be a finite number");

            auto& project = context.requireProject();
            model::setTempo (project.edit(), params.tempoBpm);
            return currentState (project);
        });

    dispatcher.registerHandler<sc::TransportSetTimeSignature> (
        [] (CommandContext& context, const schema::TransportSetTimeSignatureParams& params)
        {
            if (!std::has_single_bit (static_cast<std::uint64_t> (params.denominator)))
                throw invalidParam ("params.denominator", "must be 1, 2, 4, 8, 16 or 32");

            auto& project = context.requireProject();
            // The schema bounds both values to 1..32.
            model::setTimeSignature (project.edit(), static_cast<int> (params.numerator),
                                     static_cast<int> (params.denominator));
            return currentState (project);
        });

    dispatcher.registerHandler<sc::TransportSetLoop> (
        [] (CommandContext& context, const schema::TransportSetLoopParams& params)
        {
            auto& project = context.requireProject();
            auto& edit = project.edit();
            const auto current = model::loopOf (edit);

            auto loop = current;
            if (params.enabled)
                loop.enabled = *params.enabled;
            if (params.start)
            {
                requireTimelinePosition (edit, *params.start, "params.start");
                loop.start = *params.start;
            }
            if (params.length)
            {
                if (!std::isfinite (*params.length))
                    throw invalidParam ("params.length", "must be a finite number");
                loop.length = *params.length;
            }

            const bool rangeChanged = loop.start != current.start || loop.length != current.length;
            if ((rangeChanged || (loop.enabled && !current.enabled)) && loop.length < model::minLoopLengthBeats)
                throw invalidParam ("params.length",
                                    "the loop must be at least " + std::to_string (model::minLoopLengthBeats) +
                                        " beats long (current length " + std::to_string (loop.length) + ")");

            requireTimelinePosition (edit, loop.start + loop.length, params.length ? "params.length" : "params.start");

            if (loop != current)
                model::setLoop (edit, loop);
            return currentState (project);
        });

    // T-072: not undoable, does not make the project dirty (model/Metronome.h).
    dispatcher.registerHandler<sc::TransportSetMetronome> (
        [] (CommandContext& context, const schema::TransportSetMetronomeParams& params)
        {
            auto& project = context.requireProject();
            auto metronome = model::metronomeOf (project.edit());
            if (params.enabled)
                metronome.enabled = *params.enabled;
            if (params.countInBars)
                metronome.countInBars = *params.countInBars; // the schema bounds it to 0..2
            if (params.levelDb)
            {
                // The generated range check lets NaN through.
                if (!std::isfinite (*params.levelDb))
                    throw invalidParam ("params.levelDb", "must be a finite number");
                metronome.levelDb = *params.levelDb;
            }
            model::setMetronome (project.edit(), metronome);
            return currentState (project);
        });
}
} // namespace vibe::commands
