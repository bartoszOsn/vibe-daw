#pragma once

#include <tracktion_engine/tracktion_engine.h>

#include <functional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace vibe::model
{
/**
    Live changes of continuous controls (T-101, e.g. a fader drag): while a gesture runs, every value is written at
    once but outside the undo history; when it ends, one undo step from the value before the gesture to the final
    value is recorded (commands::GestureRegistry drives this).
*/

/** How a model setter writes. */
enum class ChangeMode
{
    undoable, ///< records an undo action in the Edit's UndoManager (the normal case)
    live,     ///< writes outside the undo history (a gesture in progress)
};

/** The UndoManager a setter passes to Tracktion/JUCE for `mode`: the Edit's, or nullptr for ChangeMode::live. */
[[nodiscard]] inline juce::UndoManager* undoManagerFor (tracktion::Edit& edit, ChangeMode mode) noexcept
{
    return mode == ChangeMode::live ? nullptr : &edit.getUndoManager();
}

/** A project value stored in one property of the Edit's state tree. */
struct StoredValue
{
    juce::ValueTree tree;
    juce::Identifier property;
    /** What an absent property means (its CachedValue default), so absent and default compare equal. */
    juce::var defaultValue = 0.0;
    /** True if `tree` is a plugin's state and the property is the stored value of one of its automatable parameters
        (master volume, send level, built-in device parameters; T-077, audio/AutomationState.h). Such a value is read
        as the parameter's explicit value while its curve has points, and written with audio::setStoredValue, so a
        gesture changes the command value of an automated parameter without fighting its automation. */
    bool attachedToParameter = false;
};

/** The value of `value` (for an automated attached parameter: its explicit value, i.e. the command value). */
[[nodiscard]] juce::var readStoredValue (tracktion::Edit& edit, const StoredValue& value);

/** Writes `newValue` into `value`, recorded in `undoManager` (nullptr: outside the undo history); an attached
    parameter's value goes through audio::setStoredValue. */
void writeStoredValue (tracktion::Edit& edit, const StoredValue& value, const juce::var& newValue,
                       juce::UndoManager* undoManager);

/**
    The values whose change is already recorded while the steps of several gestures are recorded together (T-197).
    Gestures that are open on the same value start from different values, but the value has only one change: from the
    start of the gesture that started first to now. So the recorders run oldest start first, and each records only the
    values no recorder before it has claimed. A value is claimed also if it is back at that first start: then there is
    nothing to record, although it differs from the start of a later gesture.
*/
class GestureRecording final
{
public:
    /** True if the property `property` of `tree` was not claimed yet; it is then. */
    [[nodiscard]] bool claim (const juce::ValueTree& tree, const juce::Identifier& property);

    /** The same for something that is not one property (an automation curve, a parameter of a hosted plugin). */
    [[nodiscard]] bool claim (const std::string& key);

private:
    std::vector<std::pair<juce::ValueTree, juce::Identifier>> properties;
    std::set<std::string> keys;
};

/** Records the undo actions of a finished or split gesture for the values it can claim. Called once, inside an open
   undo transaction. */
using GestureUndoRecorder = std::function<void (GestureRecording&)>;

/**
    Notes the current values of `values` (the start of a gesture) and returns the function that records the
    gesture's undo step later: one undo action per value that then differs from its start (readStoredValue), which
    writes the start value back on undo and the value it had when recorded on redo (writeStoredValue). Values that
   another gesture recorded first (GestureRecording) and values whose tree is no longer part of `edit` (e.g. the track
   was deleted meanwhile) are skipped. Nothing is changed when the actions are recorded (the properties already hold the
   final values).
*/
[[nodiscard]] GestureUndoRecorder storedValuesUndoRecorder (tracktion::Edit& edit, std::vector<StoredValue> values);

/** T-124: adds an undo action to the open transaction, the creation step of a gesture (GestureSupport.h) that also
    changes values that existed before. Undoing the step writes the current values of `values` (the gesture's start)
    back, and redoing it the values they had when it was undone. */
void coverStoredValues (tracktion::Edit& edit, const std::vector<StoredValue>& values);
} // namespace vibe::model
