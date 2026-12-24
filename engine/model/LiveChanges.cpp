#include "vibe/model/LiveChanges.h"

#include "vibe/audio/AutomationState.h"

#include <algorithm>
#include <memory>
#include <optional>
#include <utility>

namespace vibe::model
{
namespace
{
/** An automatable parameter and the stored value it is attached to. */
struct AttachedParameter
{
    tracktion::AutomatableParameter* parameter = nullptr;
    juce::CachedValue<float>* stored = nullptr;
};

/** The parameter attached to `value` (looked up each time: the plugin may have been recreated, e.g. by undoing its
    removal), or nullopt. */
std::optional<AttachedParameter> attachedParameter (tracktion::Edit& edit, const StoredValue& value)
{
    if (!value.attachedToParameter)
        return std::nullopt;
    const auto plugin = edit.getPluginCache().getPluginFor (value.tree);
    if (plugin == nullptr)
        return std::nullopt;
    if (auto* owner = dynamic_cast<audio::StoredParameterValues*> (plugin.get()))
    {
        for (auto* parameter : plugin->getAutomatableParameters())
            if (auto* stored = owner->storedValueOf (*parameter);
                stored != nullptr && stored->getPropertyID() == value.property)
                return AttachedParameter{parameter, stored};
        return std::nullopt;
    }
    if (auto* volume = dynamic_cast<tracktion::VolumeAndPanPlugin*> (plugin.get());
        volume != nullptr && value.property == tracktion::IDs::volume)
        return AttachedParameter{volume->volParam.get(), &volume->volume};
    if (auto* send = dynamic_cast<tracktion::AuxSendPlugin*> (plugin.get());
        send != nullptr && value.property == tracktion::IDs::auxSendSliderPos)
        return AttachedParameter{send->gain.get(), &send->gainLevel};
    return std::nullopt;
}

/** What a gesture has to put back: the value, and whether the property existed. An undo step recorded before or after
   the gesture may add or remove the property, so it has to find it as it was (T-197). */
struct StoredState
{
    juce::var value;
    bool present = false;
};

StoredState readState (tracktion::Edit& edit, const StoredValue& value)
{
    return {readStoredValue (edit, value), value.tree.hasProperty (value.property)};
}

/** Writes outside the undo history. */
void writeState (tracktion::Edit& edit, const StoredValue& value, const StoredState& state)
{
    writeStoredValue (edit, value, state.value, nullptr);
    auto tree = value.tree;
    if (state.present && !tree.hasProperty (value.property))
        tree.setProperty (value.property, state.value, nullptr);
    else if (!state.present && tree.hasProperty (value.property))
        tree.removeProperty (value.property, nullptr); // it holds the default, which absent means, too
}

/** Undo action of a value that a gesture changed outside the undo history (the effect of JUCE's own property change
    action, which only the ValueTree itself can create). It writes with writeStoredValue, so undo and redo of an
    automated attached parameter change its explicit value (the command value) as T-077 commands do. */
class StoredValueChangeAction final : public juce::UndoableAction
{
public:
    StoredValueChangeAction (tracktion::Edit& editToUse, StoredValue valueToChange, StoredState before,
                             StoredState after)
        : edit (editToUse)
        , value (std::move (valueToChange))
        , oldValue (std::move (before))
        , newValue (std::move (after))
    {
    }

    bool perform() override
    {
        // No-op (no notification) when recorded: the value is already set.
        writeState (edit, value, newValue);
        return true;
    }

    bool undo() override
    {
        writeState (edit, value, oldValue);
        return true;
    }

    int getSizeInUnits() override { return static_cast<int> (sizeof (*this)); }

private:
    tracktion::Edit& edit; // the UndoManager holding this action belongs to the Edit
    const StoredValue value;
    const StoredState oldValue;
    const StoredState newValue;
};

/** Undo action of coverStoredValues(). */
class CoveredValuesAction final : public juce::UndoableAction
{
public:
    CoveredValuesAction (tracktion::Edit& editToUse, std::vector<StoredValue> valuesToCover)
        : edit (editToUse)
        , values (std::move (valuesToCover))
        , starts (read())
    {
    }

    bool perform() override
    {
        write (finals); // none yet when it is recorded
        return true;
    }

    bool undo() override
    {
        finals = read();
        write (starts);
        return true;
    }

    int getSizeInUnits() override
    {
        return static_cast<int> (sizeof (*this) + values.size() * (sizeof (StoredValue) + 2 * sizeof (StoredState)));
    }

private:
    [[nodiscard]] std::vector<StoredState> read() const
    {
        std::vector<StoredState> result;
        result.reserve (values.size());
        for (const auto& value : values)
            result.push_back (readState (edit, value));
        return result;
    }

    void write (const std::vector<StoredState>& newValues)
    {
        for (std::size_t i = 0; i < newValues.size(); ++i)
            writeState (edit, values[i], newValues[i]);
    }

    tracktion::Edit& edit; // the UndoManager holding this action belongs to the Edit
    const std::vector<StoredValue> values;
    const std::vector<StoredState> starts;
    std::vector<StoredState> finals;
};
} // namespace

bool GestureRecording::claim (const juce::ValueTree& tree, const juce::Identifier& property)
{
    const auto claimed = std::make_pair (tree, property);
    if (std::find (properties.begin(), properties.end(), claimed) != properties.end())
        return false;
    properties.push_back (claimed);
    return true;
}

bool GestureRecording::claim (const std::string& key)
{
    return keys.insert (key).second;
}

juce::var readStoredValue (tracktion::Edit& edit, const StoredValue& value)
{
    if (const auto attached = attachedParameter (edit, value))
        return attached->parameter->getCurve().getNumPoints() > 0 ? attached->parameter->getCurrentExplicitValue()
                                                                  : attached->stored->get();
    return value.tree.getProperty (value.property, value.defaultValue);
}

void writeStoredValue (tracktion::Edit& edit, const StoredValue& value, const juce::var& newValue,
                       juce::UndoManager* undoManager)
{
    if (const auto attached = attachedParameter (edit, value))
    {
        // Automated or not: setStoredValue sets the explicit value of an automated parameter first; the stored
        // value's listener passes the value on (AutomationState.h).
        const auto number = static_cast<float> (newValue);
        if (!juce::exactlyEqual (static_cast<float> (readStoredValue (edit, value)), number))
            audio::setStoredValue (*attached->parameter, *attached->stored, number, undoManager);
        return;
    }
    auto tree = value.tree;
    tree.setProperty (value.property, newValue, undoManager);
}

void coverStoredValues (tracktion::Edit& edit, const std::vector<StoredValue>& values)
{
    edit.getUndoManager().perform (std::make_unique<CoveredValuesAction> (edit, values).release());
}

GestureUndoRecorder storedValuesUndoRecorder (tracktion::Edit& edit, std::vector<StoredValue> values)
{
    struct Start
    {
        StoredValue value;
        StoredState start;
    };
    std::vector<Start> starts;
    starts.reserve (values.size());
    for (auto& value : values)
    {
        auto start = readState (edit, value);
        starts.push_back (Start{std::move (value), std::move (start)});
    }

    return [&edit, starts = std::move (starts)] (GestureRecording& recording)
    {
        for (const auto& [value, start] : starts)
        {
            if (!value.tree.isValid() || value.tree.getRoot() != edit.state)
                continue; // removed from the project meanwhile
            if (!recording.claim (value.tree, value.property))
                continue; // T-197: recorded from the start of an older gesture
            const auto now = readState (edit, value);
            if (now.value == start.value)
            {
                // Back where it started: no undo step, but steps that can be redone need the property as it was.
                if (now.present != start.present)
                    writeState (edit, value, start);
                continue;
            }
            // The UndoManager takes ownership and performs the action (which changes nothing).
            edit.getUndoManager().perform (
                std::make_unique<StoredValueChangeAction> (edit, value, start, now).release());
        }
    };
}
} // namespace vibe::model
