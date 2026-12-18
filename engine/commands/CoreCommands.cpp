#include "CoreCommands.h"

#include "vibe/commands/CommandDispatcher.h"

#include <bit>
#include <cstdint>

namespace vibe::commands
{
namespace
{
namespace sc = vibe::schema::commands;

model::ProjectSettings settingsFrom (const schema::ProjectNewParams& params)
{
    model::ProjectSettings settings;

    if (params.tempoBpm)
        settings.tempoBpm = *params.tempoBpm;

    if (params.timeSignature)
    {
        const auto denominator = params.timeSignature->denominator;
        if (!std::has_single_bit (static_cast<std::uint64_t> (denominator)))
            throw CommandFailure (ErrorCode::invalidParams,
                                  "params.timeSignature.denominator: must be 1, 2, 4, 8, 16 or 32",
                                  nlohmann::json{{"path", "params.timeSignature.denominator"}});

        // The schema bounds both values to 1..32.
        settings.timeSignatureNumerator = static_cast<int> (params.timeSignature->numerator);
        settings.timeSignatureDenominator = static_cast<int> (denominator);
    }

    return settings;
}

/** Shared by edit.undo and edit.redo (their results have the same shape). */
template <typename Result>
Result undoOrRedo (CommandContext& context, bool isUndo)
{
    auto& project = context.requireProject();
    auto& undoManager = project.undoManager();

    Result result;
    if (isUndo ? !undoManager.canUndo() : !undoManager.canRedo())
    {
        result.applied = false;
        return result;
    }

    const auto description = isUndo ? undoManager.getUndoDescription() : undoManager.getRedoDescription();

    if (isUndo)
        project.edit().undo();
    else
        project.edit().redo();

    result.applied = true;
    if (description.isNotEmpty())
        result.description = description.toStdString();

    return result;
}
} // namespace

void registerCoreCommands (CommandDispatcher& dispatcher)
{
    dispatcher.registerHandler<sc::ProjectNew> (
        [] (CommandContext& context, const schema::ProjectNewParams& params)
        {
            const auto settings = settingsFrom (params); // validate before touching the open project
            context.setProject (model::Project::createEmpty (context.engine(), settings));
            return schema::ProjectNewResult{context.requireProject().snapshot()};
        },
        ProjectRequirement::none);

    dispatcher.registerHandler<sc::ProjectGet> ([] (CommandContext& context, const schema::ProjectGetParams&)
                                                { return context.requireProject().snapshot(); });

    dispatcher.registerHandler<sc::EditUndo> ([] (CommandContext& context, const schema::EditUndoParams&)
                                              { return undoOrRedo<schema::EditUndoResult> (context, true); });

    dispatcher.registerHandler<sc::EditRedo> ([] (CommandContext& context, const schema::EditRedoParams&)
                                              { return undoOrRedo<schema::EditRedoResult> (context, false); });
}
} // namespace vibe::commands
