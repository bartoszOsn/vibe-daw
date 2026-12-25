#pragma once

#include "vibe/model/LiveChanges.h"
#include "vibe/schema/Commands.h"

#include <tracktion_engine/tracktion_engine.h>

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace vibe::model
{
/**
    Device parameters (T-041): the automatable parameters of a device (see Devices.h), as reported by
    device.listParameters / device.getParameter and changed by device.setParameter.

    | device   | parameters                                    | id                                   |
    |----------|-----------------------------------------------|--------------------------------------|
    | built-in | every tracktion::AutomatableParameter         | its paramID, e.g. "level"            |
    | built-in with BuiltinDeviceType::parameterIds (the EQ, T-046) | the listed ones, in table order | the readable
   id from the table, e.g. "lowShelfGain" (unit from the table too) |
    | VST3     | the plugin's own (tracktion::ExternalAutomatableParameter); Tracktion's host-side "dry level" / "wet
   level" and the plugin's bypass parameter (device.setBypass bypasses devices) are not reported | the VST3 parameter id
   (decimal text of Vst::ParamID); the parameter index as text if the format has none | Both ids are stable across
   save/open: built-in ids are constants, VST3 ids are defined by the plugin.

    Values: `normalized` is 0..1, `value` / `minValue` / `maxValue` are plain values in the parameter's unit (the
    same names as device.setParameter's params). Built-in parameters have a plain value in their
    NormalisableRange. A VST3 parameter has a plain value only if the plugin's display text at normalized 0, at 1
    and at the current value is a finite number followed by the same unit suffix (empty or the parameter's label);
    a range like "50 Hz" .. "15.0 kHz" or a minimum shown as "-inf dB" gives no plain value (see
    detail::hostedPlainValues). A plain value is converted to normalized by the plugin's text parser, and the
    conversion is accepted only if the plugin displays the converted value as (nearly) the requested one
    (detail::hostedNormalizedForPlainValue).

    Undo and persistence (ADR-063):
    - A built-in parameter is attached to a property of the plugin's state with the Edit's UndoManager: setting it
      records the property change, and the property is saved with the Edit.
    - A VST3 parameter value lives in the plugin; Tracktion records no undo action and writes the plugin's state
      chunk into the tree only on flushes (project.save flushes outside undo). setDeviceParameter records a
      ParameterChangeAction in the Edit's UndoManager that sets the value on the live plugin; it finds the plugin
      and parameter by their ids each time, so it also works on a plugin recreated by undoing its removal.
      Consecutive changes of one parameter inside one undo transaction (one command call or one edit.batch)
      coalesce into one action.

    Message thread only.
*/

/*  Types (T-126): DeviceParameter.type, choices and defaultValue. Built-in devices: from their spec tables
    (audio::ParameterSpec, BuiltinParameterId), continuous where none is given. VST3: detail::hostedParameterType
    (ParameterText.h), from the plugin's step count, display texts and units. */

/** The device's reported parameters in the plugin's order. */
[[nodiscard]] std::vector<schema::DeviceParameter> deviceParameters (tracktion::Plugin& plugin);

/** A reported parameter (as in device.listParameters) and the Tracktion parameter behind it, whose automation curve
    automates it (T-077). */
struct AutomatableDeviceParameter
{
    std::string id;
    std::string name;
    tracktion::AutomatableParameter* parameter = nullptr; ///< never null
};

/** The device's reported parameters in the plugin's order, without reading their values (cheap). */
[[nodiscard]] std::vector<AutomatableDeviceParameter> automatableDeviceParameters (tracktion::Plugin& plugin);

/** The reported parameter with this id, or nullopt. */
[[nodiscard]] std::optional<schema::DeviceParameter> deviceParameter (tracktion::Plugin& plugin,
                                                                      std::string_view parameterId);

/** The normalized command value of a parameter that automation sets now (its curve has points and is not switched off);
    nullopt for any other parameter. */
[[nodiscard]] std::optional<float> commandValueUnderAutomation (tracktion::Plugin& plugin,
                                                                std::string_view parameterId);

/**
    Keeps values that automation plays away from the automated parameters of a hosted plugin while it exists, so that
   the plugin's own values (after a preset or state was loaded) can be read during playback (T-211). The audio thread
   goes on and only skips passing the values on; the automation takes the parameters back afterwards. Keep it short, and
   keep the plugin alive. Does nothing for a built-in device. Message thread only.
*/
class PlayedValuesHold
{
public:
    explicit PlayedValuesHold (tracktion::Plugin& plugin);
    ~PlayedValuesHold();

    PlayedValuesHold (const PlayedValuesHold&) = delete;
    PlayedValuesHold& operator= (const PlayedValuesHold&) = delete;

private:
    std::vector<tracktion::AutomatableParameter::Ptr> held;
};

/** A parameter id (as in device.listParameters) and a normalized value. */
struct ParameterValue
{
    std::string parameterId;
    float normalized = 0.0f;
};

/** The command values of a hosted plugin's parameters with automation points. */
[[nodiscard]] std::vector<ParameterValue> automatedCommandValues (tracktion::Plugin& plugin);

/** The values the hosted plugin itself has now for its parameters with automation points; the played ones, unless
    a PlayedValuesHold has been there since they were set. */
[[nodiscard]] std::vector<ParameterValue> automatedPluginValues (tracktion::Plugin& plugin);

/** Sets values of a hosted plugin's parameters without an undo action; for a parameter with automation points its
    command value. */
void applyHostedParameterValues (tracktion::Plugin& plugin, const std::vector<ParameterValue>& values);

/** Ids of the device's reported parameters, quoted and comma-separated (for error messages); "none" if empty. */
[[nodiscard]] std::string deviceParameterIds (tracktion::Plugin& plugin);

/** The normalized value (0..1) a plain value maps to, or nullopt if the parameter has no plain value or the
    plugin cannot convert this plain value (see above). Precondition: the parameter exists and `plainValue` is
    within its minValue..maxValue. */
[[nodiscard]] std::optional<float> normalizedForPlainValue (tracktion::Plugin& plugin, std::string_view parameterId,
                                                            double plainValue);

/** What a text given to device.setParameter means (T-126): exactly one of the two is set. */
struct ParameterTextValue
{
    std::optional<double> value;     ///< a plain value in the parameter's unit, not yet checked against its range
    std::optional<float> normalized; ///< 0..1
};

/** Reads a text as a value of the parameter: one of its choices (ignoring case), or a number with an optional unit
    converted to the parameter's unit (ParameterText.h); for a VST3 parameter also any text the plugin displays and
    can parse itself. nullopt if the text means no value of this parameter or the parameter does not exist. */
[[nodiscard]] std::optional<ParameterTextValue>
parameterValueForText (tracktion::Plugin& plugin, std::string_view parameterId, std::string_view text);

/** Sets the parameter to `normalized` (clamped to 0..1), recording an undo action in the Edit's UndoManager (see
    above). Does nothing (records nothing) if the parameter already has this value. Returns false if the
    parameter does not exist.
    `undoFrom` (VST3 parameters only, T-044): the value the undo action restores instead of the current one, for a
    change the plugin's editor already made (a gesture that started at `undoFrom`); the action is recorded even
    though the parameter already has `normalized`, unless `undoFrom` equals it too.
    `mode` ChangeMode::live (T-101 gestures) sets the value without recording anything (`undoFrom` is ignored); for
    an automated parameter (T-077) it sets the explicit value (the command value), as undoable changes do. */
bool setDeviceParameter (tracktion::Plugin& plugin, std::string_view parameterId, float normalized,
                         std::optional<float> undoFrom = std::nullopt, ChangeMode mode = ChangeMode::undoable);

/** T-101: notes the parameter's current value as the start of a gesture and returns the function that records the
    gesture's undo step from it to the value the parameter has then (LiveChanges.h; for an automated parameter its
    explicit value). Built-in parameters: their attached state value; VST3 parameters: a ParameterChangeAction
    (skipped if the device is gone). Returns an empty
    function if the parameter does not exist. */
[[nodiscard]] GestureUndoRecorder parameterUndoRecorder (tracktion::Plugin& plugin, std::string_view parameterId);

/** A reported parameter of a hosted (VST3) device: its id (as in device.listParameters) and the plugin's own
    parameter. */
struct HostedDeviceParameter
{
    std::string id;
    juce::AudioProcessorParameter* parameter = nullptr;
};

/** The reported parameters of a hosted (VST3) device; empty for built-in devices and unloaded plugins. */
[[nodiscard]] std::vector<HostedDeviceParameter> hostedDeviceParameters (tracktion::Plugin& plugin);

/** Sets the parameter to a plain value, recording an undo action like setDeviceParameter. A built-in parameter
    takes the plain value itself (clipped to its range, snapped to a step if discrete), so the reported value is
    exactly the one given (T-046); a VST3 parameter takes the normalized value of normalizedForPlainValue. Returns
    false if the parameter does not exist or (VST3) cannot take this plain value. Precondition as for
    normalizedForPlainValue. `mode` as for setDeviceParameter. */
bool setDeviceParameterValue (tracktion::Plugin& plugin, std::string_view parameterId, double plainValue,
                              ChangeMode mode = ChangeMode::undoable);

/** Plain values of hosted (VST3) parameters, derived from their display texts. Exposed for unit tests. */
namespace detail
{
/** A display text such as "-6.0 dB", "50 %" or "440Hz" split into its number and unit suffix. */
struct DisplayNumber
{
    double number = 0.0;
    juce::String unit; ///< the trimmed text after the number, e.g. "dB"; may be empty
    int decimals = 0;  ///< digits after the decimal point, e.g. 1 for "-6.0 dB"
};

/** The number and unit of a display text, or nullopt if the text is not a finite number optionally followed by a
    unit (letters, %, degree sign, spaces), e.g. "-inf dB", "Off" or "1,5". */
[[nodiscard]] std::optional<DisplayNumber> parseDisplayNumber (const juce::String& displayText);

struct PlainValues
{
    double value = 0.0;
    double min = 0.0;  ///< at normalized 0
    double max = 0.0;  ///< at normalized 1
    juce::String unit; ///< the display unit suffix of a hosted parameter (empty for Tracktion's own parameters)
};

/** The plain value and range of a hosted parameter: present only if its display texts at normalized 0, 1 and the
    current value are numbers with the same unit suffix, that suffix is empty or the parameter's label, and the
    ends differ. */
[[nodiscard]] std::optional<PlainValues> hostedPlainValues (const juce::AudioProcessorParameter& parameter);
/** The same with the value at `normalized` instead of the parameter's current value. */
[[nodiscard]] std::optional<PlainValues> hostedPlainValues (const juce::AudioProcessorParameter& parameter,
                                                            float normalized);

/** The normalized value for a plain value of a hosted parameter, using the parameter's text parser
    (getValueForText). nullopt if the parameter has no plain values or the plugin displays the converted value as
    something other than the requested value with the parameter's unit (tolerance: half the last displayed digit,
    and half a step for a discrete parameter); e.g. a plugin without a text parser. Does not change the parameter. */
[[nodiscard]] std::optional<float> hostedNormalizedForPlainValue (const juce::AudioProcessorParameter& parameter,
                                                                  double plainValue);
} // namespace detail
} // namespace vibe::model
