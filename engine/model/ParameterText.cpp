#include "vibe/model/ParameterText.h"

#include "vibe/model/DeviceParameters.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace vibe::model::detail
{
namespace
{
constexpr int maxTextLength = 1024;
constexpr int maxChoices = 128;
constexpr std::size_t maxPluginStringUnits = 127; // Steinberg::Vst::String128 without the terminator
/** A range that ends below this is a modulation rate, not a frequency one would pick as a pitch. */
constexpr double minTopFrequencyHz = 200.0;

/** Units that convert to each other share a quantity; `factor` is the unit's size in the quantity's base unit. */
struct Unit
{
    const char* name;
    int quantity;
    double factor;
};

constexpr std::array<Unit, 6> units{{
    {"Hz", 0, 1.0},
    {"kHz", 0, 1000.0},
    {"ms", 1, 1.0},
    {"s", 1, 1000.0},
    {"dB", 2, 1.0},
    {"%", 3, 1.0},
}};

const Unit* findUnit (const juce::String& name)
{
    const auto it =
        std::find_if (units.begin(), units.end(), [&] (const Unit& unit) { return name.equalsIgnoreCase (unit.name); });
    return it != units.end() ? &*it : nullptr;
}

/** How many `to` one `from` is, or nullopt if they do not convert. */
std::optional<double> unitRatio (const juce::String& from, const juce::String& to)
{
    if (from.equalsIgnoreCase (to))
        return 1.0;
    const auto* a = findUnit (from);
    const auto* b = findUnit (to);
    if (a == nullptr || b == nullptr || a->quantity != b->quantity)
        return std::nullopt;
    return a->factor / b->factor;
}

/** What the plugin shows at `normalized`, with the parameter's label as the unit if the text has none. */
std::optional<DisplayNumber> shownNumber (const juce::AudioProcessorParameter& parameter, float normalized)
{
    auto shown = parseDisplayNumber (parameter.getText (normalized, maxTextLength));
    if (shown && shown->unit.isEmpty())
        shown->unit = parameter.getLabel().trim();
    return shown;
}

bool isOffOnPair (const juce::String& off, const juce::String& on)
{
    static constexpr std::array<std::array<const char*, 2>, 4> pairs{
        {{"off", "on"}, {"no", "yes"}, {"false", "true"}, {"disabled", "enabled"}}};
    for (const auto& pair : pairs)
        if (off.equalsIgnoreCase (pair[0]) && on.equalsIgnoreCase (pair[1]))
            return true;
    // VST3 defines one step as a toggle; plugins without texts show 0 and 1.
    const auto a = parseDisplayNumber (off);
    const auto b = parseDisplayNumber (on);
    return a && b && a->unit.isEmpty() && b->unit.isEmpty() && juce::exactlyEqual (a->number, 0.0) &&
           juce::exactlyEqual (b->number, 1.0);
}

/** True for three or more evenly spaced numbers of one unit, e.g. "1" .. "16" or "-12 st" .. "12 st". */
bool isNumberScale (const std::vector<juce::String>& texts)
{
    if (texts.size() < 3)
        return false;
    std::vector<DisplayNumber> numbers;
    int decimals = 0;
    for (const auto& text : texts)
    {
        const auto number = parseDisplayNumber (text);
        if (!number || (!numbers.empty() && number->unit != numbers.front().unit))
            return false;
        decimals = std::max (decimals, number->decimals);
        numbers.push_back (*number);
    }
    const auto first = numbers.front().number;
    const auto step = (numbers.back().number - first) / static_cast<double> (numbers.size() - 1);
    const auto halfDigit = 0.5 * std::pow (10.0, -decimals) - 1e-9; // display rounding; "1", "2", "4" is no scale
    for (std::size_t i = 0; i < numbers.size(); ++i)
        if (std::abs (numbers[i].number - (first + step * static_cast<double> (i))) >= halfDigit)
            return false;
    return true;
}

/** The text of every step, or empty if there are too many or they do not tell the steps apart. */
std::vector<juce::String> stepTexts (const juce::AudioProcessorParameter& parameter)
{
    const auto steps = parameter.isDiscrete() ? parameter.getNumSteps() : 0;
    if (steps < 2 || steps > maxChoices)
        return {};
    std::vector<juce::String> texts;
    juce::StringArray seen;
    for (int i = 0; i < steps; ++i)
    {
        const auto text = parameter.getText (static_cast<float> (i) / static_cast<float> (steps - 1), maxTextLength);
        if (text.trim().isEmpty() || seen.contains (text.trim()))
            return {};
        seen.add (text.trim());
        texts.push_back (text);
    }
    return texts;
}

bool isFrequency (const juce::AudioProcessorParameter& parameter)
{
    double lowest = 0.0;
    double previous = 0.0;
    for (const auto position : {0.0f, 0.25f, 0.5f, 0.75f, 1.0f})
    {
        const auto shown = shownNumber (parameter, position);
        const auto ratio = shown ? unitRatio (shown->unit, "Hz") : std::nullopt;
        if (!ratio)
            return false;
        const auto hz = shown->number * *ratio;
        if (hz < previous)
            return false;
        if (position <= 0.0f)
            lowest = hz;
        previous = hz;
    }
    return previous > lowest && previous >= minTopFrequencyHz;
}
} // namespace

std::optional<double> numberInUnit (const juce::String& text, const juce::String& unit)
{
    const auto number = parseDisplayNumber (text);
    if (!number)
        return std::nullopt;
    if (number->unit.isEmpty())
        return number->number;
    const auto ratio = unitRatio (number->unit, unit);
    return ratio ? std::optional (number->number * *ratio) : std::nullopt;
}

std::optional<std::size_t> choiceIndexForText (const std::vector<std::string>& choices, const juce::String& text)
{
    const auto wanted = text.trim();
    std::optional<std::size_t> match;
    int matches = 0;
    for (std::size_t i = 0; i < choices.size(); ++i)
    {
        const auto choice = juce::String::fromUTF8 (choices[i].c_str()).trim();
        if (choice == wanted)
            return i;
        if (choice.equalsIgnoreCase (wanted))
        {
            match = i;
            ++matches;
        }
    }
    return matches == 1 ? match : std::nullopt;
}

juce::String plainText (double value)
{
    auto text = juce::String (value, 6);
    if (text.containsChar ('.'))
        text = text.trimCharactersAtEnd ("0").trimCharactersAtEnd (".");
    return text == "-0" ? juce::String ("0") : text;
}

bool fitsPluginString (const juce::String& text)
{
    using Utf16 = juce::CharPointer_UTF16;
    return Utf16::getBytesRequiredFor (text.getCharPointer()) / sizeof (Utf16::CharType) <= maxPluginStringUnits;
}

HostedParameterType hostedParameterType (const juce::AudioProcessorParameter& parameter)
{
    if (!parameter.isDiscrete())
        return {isFrequency (parameter) ? schema::ParameterType::frequency : schema::ParameterType::continuous, {}};

    const auto texts = stepTexts (parameter);
    if (texts.empty() || isNumberScale (texts))
        return {};
    HostedParameterType result;
    result.type = texts.size() == 2 && isOffOnPair (texts[0].trim(), texts[1].trim()) ? schema::ParameterType::toggle
                                                                                      : schema::ParameterType::choice;
    for (const auto& text : texts)
        result.choices.push_back (text.toStdString());
    return result;
}

std::optional<float> hostedNormalizedForText (const juce::AudioProcessorParameter& parameter, const juce::String& text)
{
    const auto wanted = text.trim();
    if (wanted.isEmpty() || !fitsPluginString (wanted))
        return std::nullopt;
    const auto parsed = [&parameter] (const juce::String& candidate) -> std::optional<float>
    {
        if (!fitsPluginString (candidate)) // a long number can grow when it is converted to a smaller unit
            return std::nullopt;
        const auto normalized = parameter.getValueForText (candidate);
        return std::isfinite (normalized) ? std::optional (std::clamp (normalized, 0.0f, 1.0f)) : std::nullopt;
    };

    // Any text the plugin shows and reads back, e.g. "-inf dB".
    if (const auto normalized = parsed (wanted);
        normalized && parameter.getText (*normalized, maxTextLength).trim().equalsIgnoreCase (wanted))
        return normalized;

    auto number = parseDisplayNumber (wanted);
    if (!number)
        return std::nullopt;
    if (number->unit.isEmpty())
        number->unit = parameter.getLabel().trim();

    // Many parsers read only the leading number, in one unit: offer the number in every unit of its quantity.
    juce::StringArray candidates{wanted, plainText (number->number)};
    for (const auto& unit : units)
        if (const auto ratio = unitRatio (number->unit, unit.name))
        {
            const auto converted = plainText (number->number * *ratio);
            candidates.addIfNotAlreadyThere (converted);
            candidates.addIfNotAlreadyThere (converted + " " + unit.name);
        }

    for (const auto& candidate : candidates)
    {
        const auto normalized = parsed (candidate);
        const auto shown = normalized ? shownNumber (parameter, *normalized) : std::nullopt;
        const auto ratio = shown ? unitRatio (shown->unit, number->unit) : std::nullopt;
        if (!ratio)
            continue;
        const auto tolerance =
            0.5 * std::pow (10.0, -shown->decimals) * *ratio + 1e-9 * std::max (1.0, std::abs (number->number));
        if (std::abs (shown->number * *ratio - number->number) <= tolerance)
            return normalized;
    }
    return std::nullopt;
}
} // namespace vibe::model::detail
