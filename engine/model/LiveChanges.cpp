#include "vibe/model/LiveChanges.h"

#include "vibe/audio/AutomationState.h"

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

/** Undo action of a value that a gesture changed outside the undo history (the effect of JUCE's own property change
    action, which only the ValueTree itself can create). It writes with writeStoredValue, so undo and redo of an
    automated attached parameter change its explicit value (the command value) as T-077 commands do. */
class StoredValueChangeAction final : public juce::UndoableAction
{
public:
    StoredValueChangeAction (tracktion::Edit& editToUse, StoredValue valueToChange, juce::var before, juce::var after)
        : edit (editToUse)
        , value (std::move (valueToChange))
        , oldValue (std::move (before))
        , newValue (std::move (after))
    {
    }

    bool perform() override
    {
        // No-op (no notification) when recorded: the value is already set.
        writeStoredValue (edit, value, newValue, nullptr);
        return true;
    }

    bool undo() override
    {
        writeStoredValue (edit, value, oldValue, nullptr);
        return true;
    }

    int getSizeInUnits() override { return static_cast<int> (sizeof (*this)); }

private:
    tracktion::Edit& edit; // the UndoManager holding this action belongs to the Edit
    const StoredValue value;
    const juce::var oldValue;
    const juce::var newValue;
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
        return static_cast<int> (sizeof (*this) + values.size() * (sizeof (StoredValue) + 2 * sizeof (juce::var)));
    }

private:
    [[nodiscard]] std::vector<juce::var> read() const
    {
        std::vector<juce::var> result;
        result.reserve (values.size());
        for (const auto& value : values)
            result.push_back (readStoredValue (edit, value));
        return result;
    }

    void write (const std::vector<juce::var>& newValues)
    {
        for (std::size_t i = 0; i < newValues.size(); ++i)
            writeStoredValue (edit, values[i], newValues[i], nullptr);
    }

    tracktion::Edit& edit; // the UndoManager holding this action belongs to the Edit
    const std::vector<StoredValue> values;
    const std::vector<juce::var> starts;
    std::vector<juce::var> finals;
};
} // namespace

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
        juce::var start;
    };
    std::vector<Start> starts;
    starts.reserve (values.size());
    for (auto& value : values)
    {
        auto start = readStoredValue (edit, value);
        starts.push_back (Start{std::move (value), std::move (start)});
    }

    return [&edit, starts = std::move (starts)]
    {
        for (const auto& [value, start] : starts)
        {
            if (!value.tree.isValid() || value.tree.getRoot() != edit.state)
                continue; // removed from the project meanwhile
            const auto now = readStoredValue (edit, value);
            if (now == start)
                continue;
            // The UndoManager takes ownership and performs the action (which changes nothing).
            edit.getUndoManager().perform (
                std::make_unique<StoredValueChangeAction> (edit, value, start, now).release());
        }
    };
}
} // namespace vibe::model
