#include "vibe/model/DeviceParameters.h"

#include "vibe/audio/AutomationState.h"
#include "vibe/audio/BuiltinEffects.h"
#include "vibe/model/Devices.h"
#include "vibe/model/ParameterText.h"

// Tracktion declares ExternalAutomatableParameter (a hosted plugin's parameter) only in its plugins translation
// unit; this header-only class is needed to map a parameter to the hosted plugin's own parameter (its index).
// The copy with Vibe's patch, the one Tracktion is compiled with (cmake/Dependencies.cmake).
#include <tracktion_engine/tracktion_ExternalAutomatableParameter.h>

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <locale>
#include <memory>
#include <optional>
#include <sstream>
#include <string>

namespace vibe::model
{
namespace
{
juce::String toJuce (std::string_view text)
{
    return juce::String::fromUTF8 (text.data(), static_cast<int> (text.size()));
}

/** A reported parameter: Tracktion's parameter and, for a hosted plugin, the plugin's own parameter. */
struct ParameterRef
{
    tracktion::AutomatableParameter* parameter = nullptr;
    juce::AudioProcessorParameter* hosted = nullptr; ///< VST3 only
    const BuiltinParameterId* alias = nullptr;       ///< built-in device with readable ids (T-046), else nullptr
    const audio::ParameterSpec* spec = nullptr;      ///< built-in device with a spec table, else nullptr
};

std::vector<ParameterRef> reportedParameters (tracktion::Plugin& plugin)
{
    std::vector<ParameterRef> result;

    // Built-in devices with a readable-id table report exactly those parameters, in table order (T-046).
    if (const auto* type = builtinDeviceTypeOf (plugin); type != nullptr && !type->parameterIds.empty())
    {
        for (const auto& alias : type->parameterIds)
            if (auto* parameter = plugin.getAutomatableParameterByID (toJuce (alias.tracktionId)).get())
                result.push_back (ParameterRef{parameter, nullptr, &alias});
        return result;
    }

    const auto* builtin = dynamic_cast<audio::BuiltinParameterPlugin*> (&plugin);
    auto* external = dynamic_cast<tracktion::ExternalPlugin*> (&plugin);
    juce::AudioPluginInstance* instance = external != nullptr ? external->getAudioPluginInstance() : nullptr;

    for (auto* parameter : plugin.getAutomatableParameters())
    {
        if (external == nullptr)
        {
            result.push_back (
                ParameterRef{parameter, nullptr, nullptr, builtin != nullptr ? builtin->specOf (*parameter) : nullptr});
            continue;
        }

        // Hosted plugins: only the plugin's own parameters, not Tracktion's host-side dry/wet.
        auto* hostedParameter = dynamic_cast<tracktion::ExternalAutomatableParameter*> (parameter);
        if (hostedParameter == nullptr || instance == nullptr)
            continue;
        const auto& parameters = instance->getParameters();
        const auto index = hostedParameter->getParameterIndex();
        if (index < 0 || index >= parameters.size())
            continue;
        // The plugin's own bypass switch is not reported: device.setBypass bypasses devices.
        auto* hosted = parameters.getUnchecked (index);
        if (hosted == instance->getBypassParameter())
            continue;
        result.push_back (ParameterRef{parameter, hosted});
    }
    return result;
}

std::string idOf (const ParameterRef& ref)
{
    if (ref.alias != nullptr)
        return std::string (ref.alias->id);
    if (auto* hosted = dynamic_cast<juce::HostedAudioProcessorParameter*> (ref.hosted))
        if (const auto id = hosted->getParameterID(); id.isNotEmpty())
            return id.toStdString();
    return ref.parameter->paramID.toStdString();
}

std::optional<ParameterRef> findParameter (tracktion::Plugin& plugin, std::string_view parameterId)
{
    for (const auto& ref : reportedParameters (plugin))
        if (idOf (ref) == parameterId)
            return ref;
    return std::nullopt;
}

/** Parses decimal text in the C locale (independent of the process locale); nullopt if it is not a number. */
std::optional<double> parseClassic (const std::string& text)
{
    std::istringstream in (text);
    in.imbue (std::locale::classic());
    double result = 0.0;
    if (!(in >> result))
        return std::nullopt;
    return result;
}

/** A built-in (float) plain value as the double with the float's shortest decimal text: 0.05f is reported as
    0.05, not 0.0500000007, so a client can pass a reported minimum back (T-046).

    Same result as parsing the plain std::to_chars (float) text, without floating-point <charconv> (Apple libc++
    has no floating std::from_chars, and floating std::to_chars needs macOS 13.3): for each digit count, the
    correctly rounded significand (and, at a power of two, its neighbours) is tried until one round-trips to the
    float. Like std::to_chars, an integer whose fixed notation (exact digits) is not longer than the scientific
    one keeps its exact value (67108872, not 67108870). */
double shortestDecimal (float value)
{
    if (!std::isfinite (value) || value == 0.0f)
        return static_cast<double> (value);
    const auto magnitude = std::fabs (value);
    constexpr int maxDigits = 9; // max_digits10 of float: always round-trips
    for (int digits = 1; digits <= maxDigits; ++digits)
    {
        std::ostringstream out;
        out.imbue (std::locale::classic());
        out << std::scientific << std::setprecision (digits - 1) << magnitude;
        const auto text = out.str(); // "d.ddde+XX"
        const auto ePos = text.find ('e');
        if (ePos == std::string::npos)
            break;
        long long significand = 0;
        for (std::size_t i = 0; i < ePos; ++i)
            if (text[i] >= '0' && text[i] <= '9')
                significand = significand * 10 + (text[i] - '0');
        const auto exponent = parseClassic (text.substr (ePos + 1));
        if (!exponent)
            break;
        const auto scale = static_cast<int> (*exponent) - (digits - 1);

        for (const auto candidate : {significand, significand + 1, significand - 1})
        {
            const auto candidateText = std::to_string (candidate);
            const auto parsed = parseClassic (candidateText + "e" + std::to_string (scale));
            if (!parsed || static_cast<float> (*parsed) != magnitude)
                continue;

            auto significantDigits = static_cast<int> (candidateText.size());
            for (auto rest = candidate; significantDigits > 1 && rest % 10 == 0; rest /= 10)
                --significantDigits;
            const auto leadingExponent = scale + static_cast<int> (candidateText.size()) - 1;
            const auto scientificLength = significantDigits + (significantDigits > 1 ? 1 : 0) + 4; // "d.ddde+XX"
            if (leadingExponent >= significantDigits && leadingExponent + 1 <= scientificLength)
                return static_cast<double> (value); // fixed notation with trailing zeros prints the exact value
            return value < 0.0f ? -*parsed : *parsed;
        }
    }
    return static_cast<double> (value);
}

/** True if the parameter's automation curve has points (T-077): its reported value is then its explicit value. */
bool isAutomated (const ParameterRef& ref)
{
    return ref.parameter->getCurve().getNumPoints() > 0;
}

/** The reported value of a hosted parameter, normalized: the plugin's value, or for an automated parameter the
    value set for it (the explicit value; the plugin has the value the automation last played). */
float hostedValueOf (const ParameterRef& ref)
{
    return isAutomated (ref) ? ref.parameter->getCurrentExplicitValue() : ref.hosted->getValue();
}

/** The reported plain value of a built-in parameter: the explicit value, the value set with a command (T-077: equal
    to the current value unless automation plays, AutomationState.h). */
float builtinValueOf (const ParameterRef& ref)
{
    return ref.parameter->getCurrentExplicitValue();
}

std::optional<detail::PlainValues> plainValuesOf (const ParameterRef& ref)
{
    if (ref.hosted == nullptr)
    {
        const auto& range = ref.parameter->valueRange;
        return detail::PlainValues{
            shortestDecimal (builtinValueOf (ref)), shortestDecimal (range.start), shortestDecimal (range.end), {}};
    }
    return detail::hostedPlainValues (*ref.hosted, hostedValueOf (ref));
}

float normalizedOf (const ParameterRef& ref)
{
    const auto value =
        ref.hosted != nullptr ? hostedValueOf (ref) : ref.parameter->valueRange.convertTo0to1 (builtinValueOf (ref));
    return std::clamp (value, 0.0f, 1.0f);
}

schema::DeviceParameter toSchema (const ParameterRef& ref)
{
    auto& parameter = *ref.parameter;
    schema::DeviceParameter result;
    result.id = idOf (ref);
    result.name = parameter.getParameterName().toStdString();
    result.normalized = normalizedOf (ref);

    if (ref.hosted != nullptr)
    {
        result.text = ref.hosted->getText (hostedValueOf (ref), 1024).toStdString();
        result.unit = ref.hosted->getLabel().toStdString();
        result.defaultNormalized = std::clamp (ref.hosted->getDefaultValue(), 0.0f, 1.0f);
        if (ref.hosted->isDiscrete())
            result.steps = ref.hosted->getNumSteps();
        auto kind = detail::hostedParameterType (*ref.hosted);
        result.type = kind.type;
        if (!kind.choices.empty())
            result.choices = std::move (kind.choices);
    }
    else
    {
        result.text = parameter.valueToString (builtinValueOf (ref)).toStdString();
        result.unit = ref.alias != nullptr ? std::string (ref.alias->unit) : parameter.getLabel().toStdString();
        if (const auto defaultValue = parameter.getDefaultValue())
            result.defaultNormalized = std::clamp (parameter.valueRange.convertTo0to1 (*defaultValue), 0.0f, 1.0f);
        if (parameter.isDiscrete())
            result.steps = parameter.getNumberOfStates();
        result.type = ref.alias != nullptr  ? ref.alias->type
                      : ref.spec != nullptr ? ref.spec->type
                                            : schema::ParameterType::continuous;
        if (ref.spec != nullptr && !ref.spec->choices.empty())
            result.choices.emplace (ref.spec->choices.begin(), ref.spec->choices.end());
    }

    if (const auto plain = plainValuesOf (ref))
    {
        result.value_ = plain->value;
        result.minValue = plain->min;
        result.maxValue = plain->max;
        if (ref.hosted == nullptr)
        {
            if (const auto defaultValue = parameter.getDefaultValue())
                result.defaultValue = shortestDecimal (*defaultValue);
        }
        else if (const auto atDefault =
                     detail::hostedPlainValues (*ref.hosted, static_cast<float> (*result.defaultNormalized)))
            result.defaultValue = atDefault->value;
    }
    return result;
}

/** T-101: the state value of a built-in device that stores `parameter` (all Vibe built-ins attach their
    parameters to float state values, AutomationState.h), or nullopt. */
std::optional<StoredValue> builtinStoredValue (tracktion::Plugin& plugin,
                                               const tracktion::AutomatableParameter& parameter)
{
    if (auto* owner = dynamic_cast<audio::StoredParameterValues*> (&plugin))
        if (auto* stored = owner->storedValueOf (parameter))
            return StoredValue{stored->getValueTree(), stored->getPropertyID(), stored->getDefault(), true};
    return std::nullopt;
}

/** Applies a normalized value to a hosted parameter, without undo. */
void applyHostedValue (const ParameterRef& ref, float normalized)
{
    if (isAutomated (ref))
    {
        // T-077: the value set for an automated parameter (its explicit value); the plugin gets it when the
        // automation does not play (setParameter would also move a single automation point to it).
        audio::setExplicitValue (*ref.parameter, normalized);
        audio::followExplicitValue (*ref.parameter);
        return;
    }
    ref.parameter->setParameter (normalized, juce::sendNotificationSync); // hosted range is 0..1
}

/** Applies a normalized value to a parameter of a hosted plugin, found by ids (see ParameterChangeAction). */
void applyHostedValue (tracktion::Edit& edit, const juce::String& deviceId, const std::string& parameterId,
                       float normalized)
{
    const auto location = findDevice (edit, deviceId.toStdString());
    if (!location)
        return;
    if (const auto ref = findParameter (*location->plugin, parameterId))
        applyHostedValue (*ref, normalized);
}

/** Sets a built-in parameter to a plain value (already clipped and snapped). Undoable: the attached state
    property's change is the undo action. Live (T-101): the state value is written outside the undo history.
    T-077: an automated parameter (and every live write) goes through audio::setStoredValue, which keeps the played
    value out of the state, so a gesture changes the command value without fighting the automation. */
void setBuiltinValue (tracktion::Plugin& plugin, const ParameterRef& ref, float plain, ChangeMode mode)
{
    auto& parameter = *ref.parameter;
    if (mode == ChangeMode::live || isAutomated (ref))
    {
        auto* owner = dynamic_cast<audio::StoredParameterValues*> (&plugin);
        if (auto* stored = owner != nullptr ? owner->storedValueOf (parameter) : nullptr)
        {
            if (!juce::exactlyEqual (parameter.getCurrentExplicitValue(), plain))
                audio::setStoredValue (parameter, *stored, plain, undoManagerFor (plugin.edit, mode));
            return;
        }
        if (mode == ChangeMode::live)
            throw std::runtime_error ("Parameter " + parameter.paramID.toStdString() + " cannot change live");
    }
    if (!juce::exactlyEqual (parameter.getCurrentValue(), plain))
        parameter.setParameter (plain, juce::sendNotificationSync);
}

/**
    Undo action of a VST3 parameter change (see DeviceParameters.h). Tracktion records nothing for a hosted
    parameter, so this action sets the value on the live plugin; it looks the plugin and parameter up by id each
    time, so it still works after the plugin was recreated (e.g. by undoing device.remove).
*/
class ParameterChangeAction final : public juce::UndoableAction
{
public:
    ParameterChangeAction (tracktion::Edit& editToUse, juce::String device, std::string parameter, float before,
                           float after)
        : edit (editToUse)
        , deviceId (std::move (device))
        , parameterId (std::move (parameter))
        , oldValue (before)
        , newValue (after)
    {
    }

    bool perform() override
    {
        applyHostedValue (edit, deviceId, parameterId, newValue);
        return true;
    }

    bool undo() override
    {
        applyHostedValue (edit, deviceId, parameterId, oldValue);
        return true;
    }

    int getSizeInUnits() override { return static_cast<int> (sizeof (*this) + parameterId.size()); }

    // JUCE only offers actions of the same transaction for coalescing: one command call or one edit.batch.
    juce::UndoableAction* createCoalescedAction (juce::UndoableAction* nextAction) override
    {
        if (auto* next = dynamic_cast<ParameterChangeAction*> (nextAction);
            next != nullptr && &next->edit == &edit && next->deviceId == deviceId && next->parameterId == parameterId)
            // The UndoManager takes ownership of the returned action.
            return std::make_unique<ParameterChangeAction> (edit, deviceId, parameterId, oldValue, next->newValue)
                .release();
        return nullptr;
    }

private:
    tracktion::Edit& edit;
    const juce::String deviceId;
    const std::string parameterId;
    const float oldValue;
    const float newValue;
};
} // namespace

std::vector<schema::DeviceParameter> deviceParameters (tracktion::Plugin& plugin)
{
    std::vector<schema::DeviceParameter> result;
    for (const auto& ref : reportedParameters (plugin))
        result.push_back (toSchema (ref));
    return result;
}

std::vector<AutomatableDeviceParameter> automatableDeviceParameters (tracktion::Plugin& plugin)
{
    std::vector<AutomatableDeviceParameter> result;
    for (const auto& ref : reportedParameters (plugin))
        result.push_back (
            AutomatableDeviceParameter{idOf (ref), ref.parameter->getParameterName().toStdString(), ref.parameter});
    return result;
}

std::vector<HostedDeviceParameter> hostedDeviceParameters (tracktion::Plugin& plugin)
{
    std::vector<HostedDeviceParameter> result;
    for (const auto& ref : reportedParameters (plugin))
        if (ref.hosted != nullptr)
            result.push_back (HostedDeviceParameter{idOf (ref), ref.hosted});
    return result;
}

std::optional<schema::DeviceParameter> deviceParameter (tracktion::Plugin& plugin, std::string_view parameterId)
{
    if (const auto ref = findParameter (plugin, parameterId))
        return toSchema (*ref);
    return std::nullopt;
}

std::optional<float> commandValueUnderAutomation (tracktion::Plugin& plugin, std::string_view parameterId)
{
    const auto ref = findParameter (plugin, parameterId);
    if (!ref || !audio::followsAutomation (*ref->parameter))
        return std::nullopt;
    return normalizedOf (*ref);
}

PlayedValuesHold::PlayedValuesHold (tracktion::Plugin& plugin)
{
    for (auto* parameter : plugin.getAutomatableParameters())
        if (auto* hosted = dynamic_cast<tracktion::ExternalAutomatableParameter*> (parameter);
            hosted != nullptr && hosted->hasAutomationPoints())
        {
            hosted->vibeHoldsPlayedValues.store (true, std::memory_order_release);
            held.emplace_back (hosted);
        }
}

PlayedValuesHold::~PlayedValuesHold()
{
    for (const auto& parameter : held)
    {
        auto& hosted = static_cast<tracktion::ExternalAutomatableParameter&> (*parameter);
        hosted.vibeHoldsPlayedValues.store (false, std::memory_order_release);
        // Tracktion passes only changed values on, so it has to know the plugin's value to play the next one.
        hosted.valueChangedByPlugin();
    }
}

std::vector<ParameterValue> automatedCommandValues (tracktion::Plugin& plugin)
{
    std::vector<ParameterValue> values;
    for (const auto& ref : reportedParameters (plugin))
        if (ref.hosted != nullptr && isAutomated (ref))
            values.push_back (ParameterValue{idOf (ref), ref.parameter->getCurrentExplicitValue()});
    return values;
}

std::vector<ParameterValue> automatedPluginValues (tracktion::Plugin& plugin)
{
    std::vector<ParameterValue> values;
    for (const auto& ref : reportedParameters (plugin))
        if (ref.hosted != nullptr && isAutomated (ref))
            values.push_back (ParameterValue{idOf (ref), ref.hosted->getValue()});
    return values;
}

void applyHostedParameterValues (tracktion::Plugin& plugin, const std::vector<ParameterValue>& values)
{
    for (const auto& value : values)
        if (const auto ref = findParameter (plugin, value.parameterId); ref && ref->hosted != nullptr)
            applyHostedValue (*ref, value.normalized);
}

std::string deviceParameterIds (tracktion::Plugin& plugin)
{
    std::string ids;
    for (const auto& ref : reportedParameters (plugin))
    {
        if (!ids.empty())
            ids += ", ";
        ids += "\"" + idOf (ref) + "\" (" + ref.parameter->getParameterName().toStdString() + ")";
    }
    return ids.empty() ? "none" : ids;
}

std::optional<float> normalizedForPlainValue (tracktion::Plugin& plugin, std::string_view parameterId,
                                              double plainValue)
{
    const auto ref = findParameter (plugin, parameterId);
    if (!ref)
        return std::nullopt;
    if (ref->hosted == nullptr)
        return std::clamp (ref->parameter->valueRange.convertTo0to1 (static_cast<float> (plainValue)), 0.0f, 1.0f);
    return detail::hostedNormalizedForPlainValue (*ref->hosted, plainValue);
}

std::optional<ParameterTextValue> parameterValueForText (tracktion::Plugin& plugin, std::string_view parameterId,
                                                         std::string_view text)
{
    const auto ref = findParameter (plugin, parameterId);
    if (!ref)
        return std::nullopt;
    const auto wanted = toJuce (text).trim();
    const auto parameter = toSchema (*ref);

    if (parameter.choices)
    {
        const auto index = detail::choiceIndexForText (*parameter.choices, wanted);
        if (!index)
            return std::nullopt;
        const auto position = static_cast<double> (*index) / static_cast<double> (parameter.choices->size() - 1);
        if (ref->hosted != nullptr)
            return ParameterTextValue{std::nullopt, static_cast<float> (position)};
        return ParameterTextValue{*parameter.minValue + position * (*parameter.maxValue - *parameter.minValue),
                                  std::nullopt};
    }

    auto unit = juce::String::fromUTF8 (parameter.unit.c_str()).trim();
    if (ref->hosted != nullptr)
    {
        if (!detail::fitsPluginString (wanted))
            return std::nullopt;
        if (const auto normalized = detail::hostedNormalizedForText (*ref->hosted, wanted))
            return ParameterTextValue{std::nullopt, normalized};
        const auto plain = plainValuesOf (*ref);
        if (!plain)
            return std::nullopt;
        if (unit.isEmpty())
            unit = plain->unit;
    }

    // Not checked against the range here: the caller reports a number out of range as such.
    auto value = detail::numberInUnit (wanted, unit);
    if (!value)
        return std::nullopt;
    for (const auto end : {*parameter.minValue, *parameter.maxValue})
        if (std::abs (*value - end) <= 1e-9 * std::max (1.0, std::abs (end)))
            value = end; // rounding of a unit conversion
    return ParameterTextValue{value, std::nullopt};
}

bool setDeviceParameterValue (tracktion::Plugin& plugin, std::string_view parameterId, double plainValue,
                              ChangeMode mode)
{
    const auto ref = findParameter (plugin, parameterId);
    if (!ref || !std::isfinite (plainValue))
        return false;
    if (ref->hosted != nullptr)
    {
        const auto normalized = detail::hostedNormalizedForPlainValue (*ref->hosted, plainValue);
        return normalized && setDeviceParameter (plugin, parameterId, *normalized, std::nullopt, mode);
    }

    // Built-in: the plain value itself (clipped to the range, snapped to a step for discrete parameters), so
    // e.g. 1 ms is stored as exactly 1, not as 1 converted to normalized and back. Attached to a state property
    // with the Edit's UndoManager: the property change is the undo action.
    auto& parameter = *ref->parameter;
    const auto plain = parameter.snapToState (parameter.getValueRange().clipValue (static_cast<float> (plainValue)));
    setBuiltinValue (plugin, *ref, plain, mode);
    return true;
}

bool setDeviceParameter (tracktion::Plugin& plugin, std::string_view parameterId, float normalized,
                         std::optional<float> undoFrom, ChangeMode mode)
{
    const auto ref = findParameter (plugin, parameterId);
    if (!ref)
        return false;
    normalized = std::clamp (normalized, 0.0f, 1.0f);
    auto& parameter = *ref->parameter;

    if (ref->hosted == nullptr)
    {
        // Attached to a state property with the Edit's UndoManager (e.g. BuiltinSynthPlugin): the property change
        // is the undo action.
        const auto plain = parameter.valueRange.convertFrom0to1 (normalized);
        if (mode == ChangeMode::live) // as the plain value (state values hold clipped, snapped plain values)
            setBuiltinValue (plugin, *ref, parameter.snapToState (parameter.getValueRange().clipValue (plain)), mode);
        else
            setBuiltinValue (plugin, *ref, plain, mode);
        return true;
    }

    const auto current = hostedValueOf (*ref);
    if (mode == ChangeMode::live)
    {
        // Tracktion records nothing for a hosted parameter: set it on the plugin directly (T-077: the explicit
        // value of an automated parameter).
        if (!juce::exactlyEqual (current, normalized))
            applyHostedValue (*ref, normalized);
        return true;
    }
    const auto before = undoFrom.has_value() ? std::clamp (*undoFrom, 0.0f, 1.0f) : current;
    if (juce::exactlyEqual (before, normalized) && juce::exactlyEqual (current, normalized))
        return true;
    auto& edit = plugin.edit;
    // The UndoManager takes ownership and performs the action.
    edit.getUndoManager().perform (std::make_unique<ParameterChangeAction> (
                                       edit, plugin.itemID.toString(), std::string (parameterId), before, normalized)
                                       .release());
    return true;
}

GestureUndoRecorder parameterUndoRecorder (tracktion::Plugin& plugin, std::string_view parameterId)
{
    const auto ref = findParameter (plugin, parameterId);
    if (!ref)
        return {};
    if (ref->hosted == nullptr)
    {
        const auto stored = builtinStoredValue (plugin, *ref->parameter);
        if (!stored)
            return {};
        return storedValuesUndoRecorder (plugin.edit, {*stored});
    }

    // The undo action sets the value on the live plugin (looked up by id when recorded, undone and redone).
    // T-077: an automated parameter's value is its explicit value (hostedValueOf).
    return [&edit = plugin.edit, deviceId = plugin.itemID.toString().toStdString(), id = std::string (parameterId),
            start = hostedValueOf (*ref)] (GestureRecording& recording)
    {
        const auto location = findDevice (edit, deviceId);
        if (!location)
            return; // removed meanwhile
        if (!recording.claim ("parameter:" + deviceId + ":" + id))
            return; // T-197: recorded from the start of an older gesture
        const auto now = findParameter (*location->plugin, id);
        if (now && now->hosted != nullptr)
            setDeviceParameter (*location->plugin, id, hostedValueOf (*now), start);
    };
}

namespace detail
{
std::optional<DisplayNumber> parseDisplayNumber (const juce::String& displayText)
{
    const auto text = displayText.trim();
    auto p = text.getCharPointer();
    const auto start = p;
    if (*p == '-' || *p == '+')
        ++p;
    int digits = 0;
    int decimals = 0;
    while (p.isDigit())
        ++p, ++digits;
    if (*p == '.')
    {
        ++p;
        while (p.isDigit())
            ++p, ++digits, ++decimals;
    }
    if (digits == 0)
        return std::nullopt;
    const auto numberLength = static_cast<int> (p - start);

    for (auto rest = p; !rest.isEmpty(); ++rest)
    {
        const auto c = *rest;
        if (!(juce::CharacterFunctions::isLetter (c) || juce::CharacterFunctions::isWhitespace (c) || c == '%' ||
              c == 0xb0 /* degree sign */))
            return std::nullopt;
    }

    const auto value = text.substring (0, numberLength).getDoubleValue();
    if (!std::isfinite (value))
        return std::nullopt;
    return DisplayNumber{value, text.substring (numberLength).trim(), decimals};
}

namespace
{
std::optional<DisplayNumber> displayed (const juce::AudioProcessorParameter& parameter, float normalized)
{
    return parseDisplayNumber (parameter.getText (normalized, 1024));
}
} // namespace

std::optional<PlainValues> hostedPlainValues (const juce::AudioProcessorParameter& parameter)
{
    return hostedPlainValues (parameter, parameter.getValue());
}

std::optional<PlainValues> hostedPlainValues (const juce::AudioProcessorParameter& parameter, float normalized)
{
    const auto min = displayed (parameter, 0.0f);
    const auto max = displayed (parameter, 1.0f);
    const auto value = displayed (parameter, normalized);
    if (!min || !max || !value)
        return std::nullopt;
    // One unit over the whole range: "50 Hz" .. "15.0 kHz" has no linear plain value in one unit.
    if (min->unit != max->unit || min->unit != value->unit)
        return std::nullopt;
    if (const auto label = parameter.getLabel().trim();
        label.isNotEmpty() && min->unit.isNotEmpty() && min->unit != label)
        return std::nullopt;
    if (juce::exactlyEqual (min->number, max->number))
        return std::nullopt;
    return PlainValues{value->number, min->number, max->number, min->unit};
}

std::optional<float> hostedNormalizedForPlainValue (const juce::AudioProcessorParameter& parameter, double plainValue)
{
    const auto plain = hostedPlainValues (parameter);
    if (!plain || !std::isfinite (plainValue))
        return std::nullopt;
    const auto converted = parameter.getValueForText (plainText (plainValue));
    if (!std::isfinite (converted))
        return std::nullopt;
    const auto normalized = std::clamp (converted, 0.0f, 1.0f);

    // Check the conversion: the plugin must display the converted value as the requested one, in the same unit.
    // This rejects parsers that read the number in another unit, fail to a default or do not exist (return 0).
    const auto shown = displayed (parameter, normalized);
    if (!shown || shown->unit != plain->unit)
        return std::nullopt;
    auto tolerance = 0.5 * std::pow (10.0, -shown->decimals);
    if (parameter.isDiscrete() && parameter.getNumSteps() > 1)
        tolerance = std::max (tolerance, std::abs (plain->max - plain->min) / (parameter.getNumSteps() - 1) / 2.0);
    tolerance += 1e-9 * std::max (1.0, std::abs (plainValue)); // float rounding
    if (std::abs (shown->number - plainValue) > tolerance)
        return std::nullopt;
    return normalized;
}
} // namespace detail
} // namespace vibe::model
