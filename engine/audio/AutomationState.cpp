#include "vibe/audio/AutomationState.h"

namespace vibe::audio
{
namespace
{
/**
    Access to AutomatableParameter's protected explicit value. Tracktion only sets it through setParameter(), which
    also changes the current value, rebuilds the curve's stream, writes the stored value and, if the curve has a
    single point, moves that point to the value; none of which is wanted when only the explicit value changes.
    A pointer to the protected member formed through a derived class may be applied to any AutomatableParameter.
    Never instantiated.
*/
struct ExplicitValueAccess final : tracktion::AutomatableParameter
{
    static void set (tracktion::AutomatableParameter& parameter, float value) noexcept
    {
        (parameter.*(&ExplicitValueAccess::currentParameterValue)).store (value);
    }
};

bool hasPoints (const tracktion::AutomatableParameter& parameter)
{
    return parameter.getCurve().getNumPoints() > 0;
}
} // namespace

void setExplicitValue (tracktion::AutomatableParameter& parameter, float value) noexcept
{
    ExplicitValueAccess::set (parameter, value);
}

void followExplicitValue (tracktion::AutomatableParameter& parameter)
{
    if (parameter.getEdit().isLoading())
        return;
    // An enabled curve with an automation stream sets the current value during playback and renders; otherwise the
    // value is the explicit value (no points, or switched off) or the single point's value. updateToFollowCurve()
    // sets it as automation does (no curve change, no undo; Tracktion writes it back to the stored value, which is
    // then the explicit value, or put back by storedValueChanged()).
    if (!followsAutomation (parameter) || !parameter.isAutomationActive())
        parameter.updateToFollowCurve (tracktion::TimePosition());
}

void applyStoredValue (tracktion::AutomatableParameter& parameter, float value)
{
    if (!hasPoints (parameter) || parameter.getEdit().isLoading())
    {
        parameter.updateFromAttachedValue();
        return;
    }
    setExplicitValue (parameter, value);
    followExplicitValue (parameter);
}

void storedValueChanged (tracktion::AutomatableParameter& parameter, juce::CachedValue<float>& stored)
{
    stored.forceUpdateOfCachedValue(); // whichever listener runs first
    auto& edit = parameter.getEdit();
    if (hasPoints (parameter) && !edit.isLoading() && !edit.getUndoManager().isPerformingUndoRedo())
    {
        // Commands set the explicit value first (setStoredValue): any other value is one Tracktion's automation
        // wrote back. Put the command value back (this notifies the listeners again, with no further change).
        const auto value = parameter.getCurrentExplicitValue();
        if (!juce::exactlyEqual (stored.get(), value))
            stored.setValue (value, nullptr);
        return;
    }
    applyStoredValue (parameter, stored.get());
}

void setStoredValue (tracktion::AutomatableParameter& parameter, juce::CachedValue<float>& stored, float value,
                     juce::UndoManager* undoManager)
{
    const auto automated = hasPoints (parameter);
    if (automated)
        setExplicitValue (parameter, value);
    stored.setValue (value, undoManager); // the listener calls storedValueChanged()
    if (automated)
        followExplicitValue (parameter);
}
} // namespace vibe::audio
