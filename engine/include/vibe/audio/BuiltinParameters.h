#pragma once

#include "vibe/audio/AutomationState.h"
#include "vibe/audio/SkippedBlocks.h"
#include "vibe/schema/Commands.h"

#include <tracktion_engine/tracktion_engine.h>

#include <cstddef>
#include <memory>
#include <span>
#include <vector>

namespace vibe::audio
{
/** A parameter of a built-in device whose parameters come from a table (BuiltinParameterPlugin). */
struct ParameterSpec
{
    const char* id;   ///< readable id, e.g. "threshold"
    const char* name; ///< display name, e.g. "Threshold"
    const char* unit; ///< "dB", "ms", "Hz", "%" or "" (no unit)
    float minValue = 0.0f;
    float maxValue = 1.0f;
    float defaultValue = 0.0f;
    float centreValue = 0.0f;               ///< plain value at normalized 0.5 (logarithmic-like skew); 0 = linear
    int decimals = 1;                       ///< decimals in the display text
    std::span<const char* const> choices{}; ///< a discrete parameter: the names of minValue, minValue + 1, ...
    /** T-126: reported to clients. choice / toggle exactly if there are choices (a toggle has two, off first);
        frequency for audible frequencies, not for modulation rates. */
    schema::ParameterType type = schema::ParameterType::continuous;
    bool wholeSteps = false;             ///< only whole steps from minValue, e.g. octaves (choices always do)
    const char* stateProperty = nullptr; ///< state property name; nullptr: "vibe" + capitalised id
};

/**
    Base of the built-in devices whose parameters come from a table: readable ids, plain values in the unit shown,
    each attached to a property of the plugin state with the Edit's UndoManager (undoable, saved with the Edit). A
    property always exists (written without undo when the plugin is created), so a project saved before a parameter
    was added opens with that parameter's default. Instruments ask blocksSkipped() when to drop their voices.
*/
class BuiltinParameterPlugin : public tracktion::Plugin, public StoredParameterValues
{
public:
    BuiltinParameterPlugin (tracktion::PluginCreationInfo info, std::span<const ParameterSpec> specs);
    ~BuiltinParameterPlugin() override;

    BuiltinParameterPlugin (const BuiltinParameterPlugin&) = delete;
    BuiltinParameterPlugin& operator= (const BuiltinParameterPlugin&) = delete;

    /** The parameter with this index in the spec table. */
    [[nodiscard]] tracktion::AutomatableParameter& parameter (std::size_t index) const noexcept
    {
        return *parameters[index];
    }

    /** The spec of one of this plugin's parameters, or nullptr. */
    [[nodiscard]] const ParameterSpec* specOf (const tracktion::AutomatableParameter& parameter) const noexcept;

    /** Current plain value of a parameter (atomic; audio thread safe). */
    [[nodiscard]] float value (std::size_t index) const noexcept { return parameters[index]->getCurrentValue(); }

    juce::String getName() const override { return displayName; }
    juce::String getShortName (int) override { return displayName; }
    juce::String getSelectableDescription() override { return displayName; }

    void restorePluginStateFromValueTree (const juce::ValueTree& source) override;
    void prepareForNextBlock (tracktion::TimePosition) override { skippedBlocks.prepared(); }

    /** T-077: the state value each parameter is attached to (AutomationState.h). */
    [[nodiscard]] juce::CachedValue<float>* storedValueOf (const tracktion::AutomatableParameter& parameter) override;

protected:
    /** The display name (plugins.list and project.get name); set by the subclass constructor. */
    juce::String displayName;

    void valueTreePropertyChanged (juce::ValueTree& tree, const juce::Identifier& property) override;

    /** Audio thread, once in every applyToBuffer(): true if the plugin was bypassed or its track silenced since the
       last call. See SkippedBlocks. */
    [[nodiscard]] bool blocksSkipped (const tracktion::PluginRenderContext& context) noexcept
    {
        return skippedBlocks.skipped (context.isRendering);
    }

private:
    SkippedBlocks skippedBlocks;
    std::vector<ParameterSpec> specs;
    std::vector<juce::Identifier> properties;
    std::vector<std::unique_ptr<juce::CachedValue<float>>> values;
    std::vector<tracktion::AutomatableParameter::Ptr> parameters;
};
} // namespace vibe::audio
