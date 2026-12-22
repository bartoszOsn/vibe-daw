#include "AutomationCommands.h"

#include "GestureSupport.h"

#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/Automation.h"
#include "vibe/model/Master.h"
#include "vibe/model/Tracks.h"

#include <algorithm>
#include <cmath>
#include <string>

namespace vibe::commands
{
namespace
{
namespace sc = vibe::schema::commands;

constexpr double beatTolerance = 1.0e-9;

CommandFailure invalidParam (const std::string& path, const std::string& reason)
{
    return CommandFailure (ErrorCode::invalidParams, path + ": " + reason, nlohmann::json{{"path", path}});
}

/** The channel's track, or nullptr for the master ("master"). */
tracktion::AudioTrack* requireChannel (tracktion::Edit& edit, const std::string& trackId)
{
    if (model::isMasterId (trackId))
        return nullptr;
    if (auto* track = model::findTrack (edit, trackId))
        return track;
    throw CommandFailure (ErrorCode::trackNotFound, "No track with id \"" + trackId + "\"",
                          nlohmann::json{{"trackId", trackId}});
}

model::AutomationTargetRef requireTarget (tracktion::Edit& edit, const std::string& trackId,
                                          const std::string& targetId)
{
    auto* track = requireChannel (edit, trackId);
    if (auto target = model::findAutomationTarget (edit, track, targetId))
        return *target;
    throw invalidParam ("params.target", "\"" + targetId + "\" is not an automation target of " +
                                             (track != nullptr ? "track \"" + trackId + "\"" : "the master") +
                                             " (see automation.listTargets)");
}

std::string number (double value)
{
    auto text = std::to_string (value);
    text.erase (text.find_last_not_of ('0') + 1);
    if (!text.empty() && text.back() == '.')
        text.pop_back();
    return text;
}
} // namespace

void registerAutomationCommands (CommandDispatcher& dispatcher)
{
    dispatcher.registerHandler<sc::AutomationListTargets> (
        [] (CommandContext& context, const schema::AutomationListTargetsParams& params)
        {
            auto& edit = context.requireProject().edit();
            auto* track = requireChannel (edit, params.trackId);
            schema::AutomationListTargetsResult result;
            for (const auto& target : model::automationTargets (edit, track))
                result.targets.push_back (model::toSchemaTarget (target));
            return result;
        });

    dispatcher.registerHandler<sc::AutomationGet> (
        [] (CommandContext& context, const schema::AutomationGetParams& params)
        {
            auto& edit = context.requireProject().edit();
            const auto target = requireTarget (edit, params.trackId, params.target);
            return schema::AutomationGetResult{model::automationLane (edit, target)};
        });

    // The schema bounds beats (0..100000) and curves (-1..1); values depend on the target.
    dispatcher.registerHandler<sc::AutomationSetPoints> (
        [] (CommandContext& context, const schema::AutomationSetPointsParams& params)
        {
            auto& edit = context.requireProject().edit();
            auto target = requireTarget (edit, params.trackId, params.target);

            const auto minValue = model::automationMinValue (target.kind);
            const auto maxValue = model::automationMaxValue (target.kind);
            std::vector<model::AutomationPointValue> points;
            for (std::size_t i = 0; i < params.points.size(); ++i)
            {
                const auto& point = params.points[i];
                const auto path = "params.points[" + std::to_string (i) + "]";
                if (!std::isfinite (point.value_) || point.value_ < minValue || point.value_ > maxValue)
                    throw invalidParam (path + ".value", "must be from " + number (minValue) + " to " +
                                                             number (maxValue) + " for target \"" + target.id + "\" (" +
                                                             model::automationUnit (target.kind) + ")");
                points.push_back ({point.beat, point.value_, point.curve.value_or (0.0)});
            }

            if (points.empty() && !(params.start && params.end))
                throw invalidParam ("params.points",
                                    "give at least one point, or start and end to clear a range (or use "
                                    "automation.removePoints)");

            const auto [first, last] =
                std::minmax_element (points.begin(), points.end(),
                                     [] (const model::AutomationPointValue& a, const model::AutomationPointValue& b)
                                     { return a.beat < b.beat; });
            const auto start = params.start.value_or (points.empty() ? 0.0 : first->beat);
            const auto end = params.end.value_or (points.empty() ? 0.0 : last->beat);
            if (start > end)
                throw invalidParam ("params.end", "must not be less than start (" + number (start) + ")");
            for (std::size_t i = 0; i < points.size(); ++i)
                if (points[i].beat < start - beatTolerance || points[i].beat > end + beatTolerance)
                    throw invalidParam ("params.points[" + std::to_string (i) + "].beat",
                                        "must be within start..end (" + number (start) + ".." + number (end) + ")");

            // Points that stay (outside start..end) + the new ones.
            std::size_t total = points.size();
            for (const auto& existing : model::automationLane (edit, target).points)
                if (existing.beat < start - beatTolerance || existing.beat > end + beatTolerance)
                    ++total;
            if (total > static_cast<std::size_t> (model::maxAutomationPoints))
                throw CommandFailure (
                    ErrorCode::limitExceeded,
                    "Target \"" + target.id + "\" cannot hold more than " +
                        std::to_string (model::maxAutomationPoints) + " automation points",
                    nlohmann::json{{"what", "automationPoints"}, {"limit", model::maxAutomationPoints}});

            // T-102: an optional `gesture` applies the points live (gesture_support::applyChange); a track's fader
            // created for its first volume/pan points is an ordinary step that covers the gesture while it is the
            // newest one. An ordinary undo step recorded while the gesture is open splits it in two.
            const auto channel = model::isMasterId (params.trackId) ? std::string ("master") : params.trackId;
            gesture_support::applyChange (
                context, params.gesture, sc::AutomationSetPoints::name, "automation:" + channel + ":" + target.id,
                [&] { return model::automationUndoRecorder (edit, channel, target); },
                [&] (model::ChangeMode mode)
                {
                    model::ensureAutomationParameter (edit, target);
                    model::replaceAutomationPoints (edit, target, start, end, points, mode);
                },
                [&]
                {
                    if (target.parameter != nullptr)
                        return false;
                    model::ensureAutomationParameter (edit, target);
                    return true;
                },
                // Split by interleaved undo steps (an agent's edit or a tempo change during the drag): their actions
                // refer to the curve's state at that moment (CommandDispatcher::splitGestures).
                [&edit, channel, targetId = target.id]
                { return model::automationUndoRecorder (edit, channel, targetId); });
            return schema::AutomationSetPointsResult{model::automationLane (edit, target)};
        });

    dispatcher.registerHandler<sc::AutomationRemovePoints> (
        [] (CommandContext& context, const schema::AutomationRemovePointsParams& params)
        {
            auto& edit = context.requireProject().edit();
            const auto target = requireTarget (edit, params.trackId, params.target);
            if (params.start && params.end && *params.start > *params.end)
                throw invalidParam ("params.end", "must not be less than start (" + number (*params.start) + ")");
            model::removeAutomationPoints (edit, target, params.start, params.end);
            return schema::AutomationRemovePointsResult{model::automationLane (edit, target)};
        });

    dispatcher.registerHandler<sc::AutomationSetEnabled> (
        [] (CommandContext& context, const schema::AutomationSetEnabledParams& params)
        {
            auto& edit = context.requireProject().edit();
            const auto target = requireTarget (edit, params.trackId, params.target);
            if (model::automationPointCount (target) == 0)
                throw invalidParam ("params.target", "target \"" + target.id +
                                                         "\" has no automation points (add some with "
                                                         "automation.setPoints)");
            model::setAutomationEnabled (target, params.enabled);
            return schema::AutomationSetEnabledResult{model::automationLane (edit, target)};
        });
}
} // namespace vibe::commands
