#include "vibe/audio/BuiltinParameters.h"

#include <algorithm>
#include <cmath>

namespace vibe::audio
{
namespace
{
/** True for a parameter that only takes whole steps from minValue: a choice or a whole number. */
bool isStepped (const ParameterSpec& spec)
{
    return !spec.choices.empty() || spec.wholeSteps;
}

/** The plain value range of a spec: linear, skewed so that centreValue is at 0.5, or whole steps. */
juce::NormalisableRange<float> rangeOf (const ParameterSpec& spec)
{
    if (isStepped (spec))
        return {spec.minValue, spec.maxValue, 1.0f};
    juce::NormalisableRange<float> range (spec.minValue, spec.maxValue);
    // A centre of 0 means linear, also in a range around 0.
    if (!juce::exactlyEqual (spec.centreValue, 0.0f) && spec.centreValue > spec.minValue &&
        spec.centreValue < spec.maxValue)
        range.setSkewForCentre (spec.centreValue);
    return range;
}

juce::String textOf (const ParameterSpec& spec, float value)
{
    if (!spec.choices.empty())
    {
        const auto index = static_cast<std::size_t> (std::clamp (static_cast<int> (std::lround (value - spec.minValue)),
                                                                 0, static_cast<int> (spec.choices.size()) - 1));
        return spec.choices[index];
    }
    const juce::String unit (spec.unit);
    return juce::String (value, spec.decimals) + (unit.isEmpty() ? juce::String() : " " + unit);
}

/** A parameter made from a spec: unit label, display text, whole steps for choices and whole numbers. */
class SpecParameter final : public tracktion::AutomatableParameter
{
public:
    SpecParameter (const ParameterSpec& specToUse, tracktion::AutomatableEditItem& owner)
        : AutomatableParameter (specToUse.id, specToUse.name, owner, rangeOf (specToUse))
        , spec (specToUse)
    {
        valueToStringFunction = [s = spec] (float value) { return textOf (s, value); };
        stringToValueFunction = [s = spec] (const juce::String& text)
        {
            for (std::size_t i = 0; i < s.choices.size(); ++i)
                if (text.trim().equalsIgnoreCase (s.choices[i]))
                    return s.minValue + static_cast<float> (i);
            return text.retainCharacters ("0123456789.-+eE").getFloatValue();
        };
    }

    ~SpecParameter() override { notifyListenersOfDeletion(); }

    juce::String getLabel() override { return spec.unit; }

    bool isDiscrete() const override { return isStepped (spec); }
    int getNumberOfStates() const override
    {
        return isStepped (spec) ? static_cast<int> (std::lround (spec.maxValue - spec.minValue)) + 1 : 0;
    }
    float getValueForState (int state) const override { return spec.minValue + static_cast<float> (state); }
    int getStateForValue (float value) const override
    {
        return std::clamp (static_cast<int> (std::lround (value - spec.minValue)), 0,
                           std::max (0, getNumberOfStates() - 1));
    }
    float snapToState (float value) const override
    {
        return isDiscrete() ? getValueForState (getStateForValue (value)) : value;
    }
    juce::StringArray getAllLabels() const override
    {
        juce::StringArray labels;
        for (const auto* choice : spec.choices)
            labels.add (choice);
        return labels;
    }

private:
    const ParameterSpec spec;
};
} // namespace

BuiltinParameterPlugin::BuiltinParameterPlugin (tracktion::PluginCreationInfo info,
                                                std::span<const ParameterSpec> specTable)
    : tracktion::Plugin (info)
    , specs (specTable.begin(), specTable.end())
{
    for (const auto& spec : specs)
    {
        // State property "vibe" + id with the first letter capitalised, e.g. "vibeThreshold", unless given.
        const juce::String id (spec.id);
        const juce::Identifier property (spec.stateProperty != nullptr
                                             ? juce::String (spec.stateProperty)
                                             : "vibe" + id.substring (0, 1).toUpperCase() + id.substring (1));
        properties.push_back (property);

        // The property always exists (written without undo here): undoing the first change then restores the
        // old value instead of removing the property, and the parameter's write-back
        // of that value records nothing (recording during undo is not allowed).
        if (!state.hasProperty (property))
            state.setProperty (property, spec.defaultValue, nullptr);
        auto cached = std::make_unique<juce::CachedValue<float>> (state, property, getUndoManager(), spec.defaultValue);

        // Reference counted: the Ptr owns the parameter (as in Tracktion's Plugin::addParam).
        tracktion::AutomatableParameter::Ptr parameter = std::make_unique<SpecParameter> (spec, *this).release();
        addAutomatableParameter (parameter);
        parameter->attachToCurrentValue (*cached);
        values.push_back (std::move (cached));
        parameters.push_back (parameter);
    }
}

BuiltinParameterPlugin::~BuiltinParameterPlugin()
{
    for (auto& parameter : parameters)
        parameter->detachFromCurrentValue();
}

void BuiltinParameterPlugin::valueTreePropertyChanged (juce::ValueTree& tree, const juce::Identifier& property)
{
    // Undo/redo and loading change the property, not the parameter: bring the parameter (read by the audio thread)
    // up to date. Setting the parameter writes the same value back, which records nothing.
    if (tree == state)
    {
        // (Only parameters already created: the constructor writes missing properties before creating each.)
        for (std::size_t i = 0; i < parameters.size(); ++i)
        {
            if (properties[i] == property)
            {
                storedValueChanged (*parameters[i], *values[i]); // T-077
            }
        }
    }
    tracktion::Plugin::valueTreePropertyChanged (tree, property);
}

void BuiltinParameterPlugin::restorePluginStateFromValueTree (const juce::ValueTree& source)
{
    // Explicit defaults: copyPropertiesToCachedValues would reset a missing property, removing it from the state.
    for (std::size_t i = 0; i < specs.size(); ++i)
    {
        *values[i] = static_cast<float> (source.getProperty (properties[i], specs[i].defaultValue));
        applyStoredValue (*parameters[i], values[i]->get());
    }
}

juce::CachedValue<float>* BuiltinParameterPlugin::storedValueOf (const tracktion::AutomatableParameter& parameter)
{
    for (std::size_t i = 0; i < parameters.size(); ++i)
        if (parameters[i].get() == &parameter)
            return values[i].get();
    return nullptr;
}

const ParameterSpec* BuiltinParameterPlugin::specOf (const tracktion::AutomatableParameter& parameter) const noexcept
{
    for (std::size_t i = 0; i < parameters.size(); ++i)
        if (parameters[i].get() == &parameter)
            return &specs[i];
    return nullptr;
}
} // namespace vibe::audio
