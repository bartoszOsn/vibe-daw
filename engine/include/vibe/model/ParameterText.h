#pragma once

#include "vibe/schema/Commands.h"

#include <juce_audio_processors/juce_audio_processors.h>

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

/**
    Parameter types and display texts (T-126), used by DeviceParameters.cpp. Exposed for unit tests.
    Message thread only (display texts come from the plugin's controller).
*/
namespace vibe::model::detail
{
/** The number in `text` converted to `unit`: "1.2 kHz" in "Hz" is 1200. Knows Hz / kHz, ms / s, dB and % (ignoring
    case); any other unit only as itself. A number without a unit is in `unit`. nullopt if the text is not a number
    with an optional unit (parseDisplayNumber) or its unit does not convert to `unit`. */
[[nodiscard]] std::optional<double> numberInUnit (const juce::String& text, const juce::String& unit);

/** The index of the choice with this text: the exact one, else the only one that matches ignoring case. */
[[nodiscard]] std::optional<std::size_t> choiceIndexForText (const std::vector<std::string>& choices,
                                                             const juce::String& text);

/** A plain value as text for a plugin's parser: fixed-point, no exponent, no trailing zeros ("-6", "0.25"). */
[[nodiscard]] juce::String plainText (double value);

struct HostedParameterType
{
    schema::ParameterType type = schema::ParameterType::continuous;
    std::vector<std::string> choices; ///< the text of every step, for choice and toggle only
};

/**
    The type of a hosted (VST3) parameter, only from what the plugin says:
    - toggle: two steps shown as an off / on pair (Off/On, No/Yes, False/True, Disabled/Enabled, 0/1);
    - choice: 2..128 steps with different, non-empty texts, unless they are evenly spaced numbers of one unit
      (three or more), which are a stepped number;
    - frequency: no steps, a display text in Hz or kHz (in the text or as the parameter's label) over the whole
      range, rising, up to at least 200 Hz (below that it is a modulation rate);
    - continuous: everything else.
*/
[[nodiscard]] HostedParameterType hostedParameterType (const juce::AudioProcessorParameter& parameter);

/** True if `text` fits a VST3 string (String128: 127 UTF-16 units and the terminator). Longer text must not reach a
    plugin: its parser may copy the text into such a buffer. */
[[nodiscard]] bool fitsPluginString (const juce::String& text);

/** The normalized value a text means for a hosted parameter without choices, using the plugin's text parser: the
    text itself, or its number written in the units the parser may expect. Accepted only if the plugin displays the
    result as the requested text or number (within half of its last digit); otherwise nullopt. Also nullopt for a
    text that is too long (fitsPluginString). Unlike hostedNormalizedForPlainValue this also works for a range shown
    in two units ("50 Hz" .. "15.0 kHz"). */
[[nodiscard]] std::optional<float> hostedNormalizedForText (const juce::AudioProcessorParameter& parameter,
                                                            const juce::String& text);
} // namespace vibe::model::detail
