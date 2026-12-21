#pragma once

#include <tracktion_engine/tracktion_engine.h>

namespace vibe::audio
{
/**
    Automation of parameters attached to a stored value (T-077).

    A Tracktion parameter has three values: the explicit value (AutomatableParameter::getCurrentExplicitValue(), the
    value set for it, which automation never changes), the current value (what the audio thread reads: the explicit
    value, or the curve's value while automation plays) and, for an attached parameter, the stored value (a
    juce::CachedValue on the plugin's state, saved with the Edit and changed with undo). Tracktion writes every value
    its automation plays back into the stored value (without undo, asynchronously on the message thread).

    Vibe keeps the stored value equal to the explicit value, i.e. the value set with a command, at all times:
    - Commands change an automated parameter with setStoredValue() (explicit value first, then the stored value with
      undo); undo, redo and loading change the stored value, and the plugin's listener passes it on with
      storedValueChanged().
    - Any other change of an automated parameter's stored value is Tracktion writing a played value back:
      storedValueChanged() puts the explicit value back at once (without undo).
    So reports, saved projects and undo history only ever see command values, and a parameter whose automation is
    switched off or removed plays its command value again (Tracktion's curve source then follows the explicit
    value), whatever was played or rendered before.

    "Automated" here means the curve has points, enabled or not. A parameter without points behaves as before T-077
    (AutomatableParameter::updateFromAttachedValue()).

    Message thread only (none of this runs on the audio thread).
*/

/** True while automation sets the parameter: its curve has points and is not bypassed. */
[[nodiscard]] inline bool followsAutomation (const tracktion::AutomatableParameter& parameter)
{
    const auto& curve = parameter.getCurve();
    return curve.getNumPoints() > 0 && !static_cast<bool> (curve.state.getProperty (tracktion::IDs::bypass, false));
}

/** Sets the parameter's explicit value only: no write-back, no curve change, no notification. */
void setExplicitValue (tracktion::AutomatableParameter& parameter, float value) noexcept;

/** Lets the parameter's current value follow its explicit value (or a single enabled point) unless a playing
    automation stream sets it. No-op while the Edit loads. */
void followExplicitValue (tracktion::AutomatableParameter& parameter);

/** Makes `value` the parameter's explicit value and lets the current value follow (see the header comment); for a
    parameter without automation points the same as updateFromAttachedValue(). */
void applyStoredValue (tracktion::AutomatableParameter& parameter, float value);

/** Listener helper: the stored value attached to `parameter` changed (see the header comment). */
void storedValueChanged (tracktion::AutomatableParameter& parameter, juce::CachedValue<float>& stored);

/** Command helper: sets the parameter attached to `stored` to `value` (recorded in `undoManager`). */
void setStoredValue (tracktion::AutomatableParameter& parameter, juce::CachedValue<float>& stored, float value,
                     juce::UndoManager* undoManager);

/** A plugin whose automatable parameters are attached to float stored values (the built-in devices). */
class StoredParameterValues
{
public:
    /** The stored value `parameter` is attached to, or nullptr if it is not one of the plugin's. */
    [[nodiscard]] virtual juce::CachedValue<float>*
    storedValueOf (const tracktion::AutomatableParameter& parameter) = 0;

protected:
    StoredParameterValues() = default;
    ~StoredParameterValues() = default;
    StoredParameterValues (const StoredParameterValues&) = default;
    StoredParameterValues& operator= (const StoredParameterValues&) = default;
};
} // namespace vibe::audio
