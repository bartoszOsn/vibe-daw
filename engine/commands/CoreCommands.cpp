#include "CoreCommands.h"

#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/Automation.h"
#include "vibe/model/ClipWarp.h"
#include "vibe/model/Project.h"
#include "vibe/model/Transport.h"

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

/** JUCE's redo list may hold steps that a failed command's rollback brought back (see model::SavePoint);
    only the steps the save point knows can be redone. */
bool canRedo (model::Project& project)
{
    return project.undoManager().canRedo() && project.savePoint().redoStepCount() > 0;
}

/** Shared by edit.undo and edit.redo (their results have the same shape). */
template <typename Result>
Result undoOrRedo (CommandContext& context, bool isUndo)
{
    auto& project = context.requireProject();
    auto& undoManager = project.undoManager();

    Result result;
    if (isUndo ? !undoManager.canUndo() : !canRedo (project))
    {
        result.applied = false;
        return result;
    }

    const auto description = isUndo ? undoManager.getUndoDescription() : undoManager.getRedoDescription();

    auto& edit = project.edit();
    const auto bpm = edit.tempoSequence.getTempo (0)->getBpm();
    const auto playhead = edit.tempoSequence.toBeats (model::playheadTime (edit)).inBeats();

    if (isUndo)
    {
        project.edit().undo();
        project.savePoint().undone();
    }
    else
    {
        project.edit().redo();
        project.savePoint().redone();
    }
    // T-198: the play head has the loop at once. With another tempo the loop is at another time, so the playhead, which
    // Tracktion keeps at its beat only within the loop it knows, has to be put there.
    if (auto& transport = edit.getTransport();
        transport.isPlaying() && transport.looping.get() && edit.tempoSequence.getTempo (0)->getBpm() != bpm)
        model::setPlayheadBeats (edit, playhead);
    else
        model::applyLoopToPlayHead (edit);
    // T-122: tracks that the undo/redo adds, removes, groups or ungroups follow mute and solo at once.
    project.edit().updateMuteSoloStatuses();
    // T-077: automation curves changed by the undo/redo play (and render) at once, not after Tracktion's timer.
    model::refreshAutomation (project.edit());
    // T-071: track inputs changed by the undo/redo are assigned at once.
    project.inputs().applyIfPending();
    // T-134: stretched audio that a clip needs again is made, and playback changes to it. Records nothing.
    if (auto* const warp = project.warpedAudio())
        warp->update();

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

    dispatcher.registerHandler<sc::EditGetHistory> (
        [] (CommandContext& context, const schema::EditGetHistoryParams&)
        {
            auto& project = context.requireProject();
            auto& undoManager = project.undoManager();
            schema::EditGetHistoryResult result;
            result.canUndo = undoManager.canUndo();
            result.canRedo = canRedo (project);
            if (result.canUndo && undoManager.getUndoDescription().isNotEmpty())
                result.undoDescription = undoManager.getUndoDescription().toStdString();
            if (result.canRedo && undoManager.getRedoDescription().isNotEmpty())
                result.redoDescription = undoManager.getRedoDescription().toStdString();
            return result;
        });

    dispatcher.registerHandler<sc::EditRedo> ([] (CommandContext& context, const schema::EditRedoParams&)
                                              { return undoOrRedo<schema::EditRedoResult> (context, false); });
}
} // namespace vibe::commands
