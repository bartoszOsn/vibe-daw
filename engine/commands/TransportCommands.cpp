#include "TransportCommands.h"

#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/Metronome.h"
#include "vibe/model/Transport.h"

#include <bit>
#include <cmath>
#include <cstdint>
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
    return state;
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

    dispatcher.registerHandler<sc::TransportStop> (
        [] (CommandContext& context, const schema::TransportStopParams&)
        {
            auto& project = context.requireProject();
            project.playback().stop();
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
