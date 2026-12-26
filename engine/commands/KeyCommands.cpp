#include "KeyCommands.h"

#include "ClipCommandSupport.h"

#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/KeyChanges.h"

#include <cmath>
#include <string>

namespace vibe::commands
{
namespace
{
namespace sc = vibe::schema::commands;
using clip_support::invalidParam;

/** The schema bounds a start to 0 and above, but lets NaN through. */
void requireStart (tracktion::Edit& edit, double beats)
{
    if (!std::isfinite (beats))
        throw invalidParam ("params.start", "must be a finite number");
    if (edit.tempoSequence.toTime (tracktion::BeatPosition::fromBeats (beats)) > tracktion::Edit::getMaximumEditEnd())
        throw invalidParam ("params.start", "is beyond the end of the timeline");
}

void requireKeyChange (tracktion::Edit& edit, const std::string& id)
{
    if (!model::findKeyChange (edit, id))
        throw invalidParam ("params.keyChangeId",
                            "there is no key change with id \"" + id + "\" (see keyChanges in project.get)");
}
} // namespace

void registerKeyCommands (CommandDispatcher& dispatcher)
{
    dispatcher.registerHandler<sc::KeySet> (
        [] (CommandContext& context, const schema::KeySetParams& params)
        {
            auto& edit = context.requireProject().edit();
            const auto start = params.start.value_or (0.0);
            requireStart (edit, start);
            if (model::keyChangesOf (edit).size() >= static_cast<std::size_t> (model::maxKeyChanges) &&
                !model::keyChangeStartingAt (edit, start))
                throw CommandFailure (ErrorCode::limitExceeded,
                                      "The project cannot hold more than " + std::to_string (model::maxKeyChanges) +
                                          " key changes",
                                      nlohmann::json{{"what", "keyChanges"}, {"limit", model::maxKeyChanges}});
            return schema::KeySetResult{model::setKey (edit, start, {params.root, params.scale})};
        });

    dispatcher.registerHandler<sc::KeyMove> (
        [] (CommandContext& context, const schema::KeyMoveParams& params)
        {
            auto& edit = context.requireProject().edit();
            requireKeyChange (edit, params.keyChangeId);
            requireStart (edit, params.start);
            if (const auto there = model::keyChangeStartingAt (edit, params.start);
                there && there->id != params.keyChangeId)
                throw invalidParam ("params.start", "the key change \"" + there->id + "\" (" + there->name +
                                                        ") begins there; remove it first (key.remove)");
            return schema::KeyMoveResult{model::moveKeyChange (edit, params.keyChangeId, params.start)};
        });

    dispatcher.registerHandler<sc::KeyRemove> (
        [] (CommandContext& context, const schema::KeyRemoveParams& params)
        {
            auto& edit = context.requireProject().edit();
            requireKeyChange (edit, params.keyChangeId);
            model::removeKeyChange (edit, params.keyChangeId);
            return schema::KeyRemoveResult{model::keyChangesOf (edit)};
        });
}
} // namespace vibe::commands
