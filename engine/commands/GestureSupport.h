#pragma once

#include "vibe/commands/Gestures.h"
#include "vibe/commands/Previews.h"
#include "vibe/schema/Commands.h"

#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace vibe::commands
{
class CommandContext;

namespace gesture_support
{
/**
    Runs the change of a command that takes an optional `gesture` (T-101, see Gestures.h). Without a gesture,
    `apply` runs with ChangeMode::undoable. With one: a call that opens the gesture first notes the start value
    (`startRecorder`, called before anything changes) and every call applies its value with ChangeMode::live; the
    "end" call then records the gesture's single undo step into the command's transaction. "end" for a gesture that
    is not open is an ordinary undoable change. `target` names the changed value (a gesture id cannot switch
    targets: invalid_params). Validate the params before calling this.
    `create` (optional) runs when a gesture opens, before `startRecorder`: it creates what the value needs if it is
    missing (e.g. the master's pan fader) as an ordinary undo step of this call and returns true if it did; that
    step then covers the whole gesture as long as it stays the newest one (see openAfterCreation).
    T-102 / T-107: an ordinary undo step recorded while the gesture is open splits it (OpenGesture); its next call
    then runs `create` and `startRecorder` again, from the state the interleaved step left, before it applies its
    value.
*/
void applyChange (CommandContext& context, const std::optional<schema::Gesture>& gesture, std::string_view method,
                  const std::string& target, const std::function<model::GestureUndoRecorder()>& startRecorder,
                  const std::function<void (model::ChangeMode)>& apply, const std::function<bool()>& create = {});

/** invalid_params if `id` cannot be a gesture id. */
void checkId (const std::string& id);

/** T-156: a call of a command whose `gesture` is a preview. */
struct PreviewedChange
{
    std::string_view method;
    /** Preview::target and Preview::variant (the parameters as text). */
    std::string target;
    std::string variant;
    /** The parameters change nothing: "end" only takes the preview back and `check` does not run. */
    bool cancels = false;
    /** Throws CommandFailure if the change cannot be made, e.g. because a note does not exist. */
    std::function<void()> check;
    /** Changes the project and returns what takes a live change back. Gets ChangeMode::undoable for a call without a
        gesture or with phase "end", ChangeMode::live for the others. A live one is kept and runs again after other
        commands, so it must capture ids, not objects, and cope with a clip that is gone. */
    std::function<Preview::Restore (model::ChangeMode)> apply;
};

/**
    T-156: runs `change` (Previews.h). Calls that change nothing do not fail for objects that are gone: a cancel, a
    repeated call with the same parameters, and calls of a preview whose project was replaced. The dispatcher removes
    the preview of an "end" that fails (CommandDispatcher::run).
*/
void applyPreviewed (CommandContext& context, const std::optional<schema::Gesture>& gesture, PreviewedChange change);

/** Records the steps of `gestures` (oldest start first) as one undo step; split gestures (OpenGesture) restart at their
    next call. Returns the gestures that recorded anything (none if recording failed). Several undo steps recorded one
    after the other for gestures that were open together share one `recording` (T-197). */
std::vector<const OpenGesture*> recordGestureSteps (CommandContext& context, const std::vector<OpenGesture*>& gestures,
                                                    model::GestureRecording& recording);

/** T-124: splits every open gesture (OpenGesture) from inside a live call of `method` that is about to record an undo
    step which depends on values other gestures may be changing (the dispatcher splits nothing before live calls).
    Call it before the command records anything; its step then goes into a new transaction. */
void splitOpenGestures (CommandContext& context, std::string_view method);

/** Checks the id of a gesture that a creating command (send.add) starts: invalid_params if it is empty, too long or
    already open, limit_exceeded if too many gestures are open. Call before creating anything. */
void checkNewGesture (CommandContext& context, const schema::Gesture& gesture);

/**
    Opens a gesture right after the command created the value it changes (send.add creates a send at its level; the
    gesture continues with send.setLevel calls on `target`). The creation itself is the command's ordinary undo
    step. When the gesture ends, `recorder` (made now, from the created value) records the value change as one more
    step, unless the creation is still the newest undo step: then that step alone covers the gesture (its undo
    removes the created object, its redo brings it back with the final value, which the object's state holds).
    Phase "end" opens nothing (the command was an ordinary change). Split like any gesture (T-107): its next
    send.setLevel call notes a new start; a split while the creation is still the newest step records nothing (the
    creation's undo removes the send with the level it has then, its redo brings that level back).
*/
void openAfterCreation (CommandContext& context, const schema::Gesture& gesture, std::string_view method,
                        const std::string& target, model::GestureUndoRecorder recorder);
} // namespace gesture_support
} // namespace vibe::commands
