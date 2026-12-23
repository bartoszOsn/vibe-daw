#include "DeviceCommandSupport.h"

#include "vibe/model/DeviceParameters.h"
#include "vibe/model/DevicePresets.h"
#include "vibe/model/Devices.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <string_view>

namespace vibe::commands::device_support
{
namespace
{
std::string number (double value)
{
    return juce::String (value).toStdString();
}

/** Why `text` is no value of the parameter, and what is (T-126). */
std::string unreadableText (const schema::DeviceParameter& parameter, const std::string& text)
{
    const auto problem = "\"" + text + "\" is not a value of parameter \"" + parameter.name + "\"; ";
    if (parameter.choices)
    {
        std::string choices;
        for (const auto& choice : *parameter.choices)
            choices += (choices.empty() ? "\"" : ", \"") + choice + "\"";
        return problem + "its choices: " + choices;
    }
    return problem + "give a number with a decimal point" +
           (parameter.unit.empty() ? std::string() : " and optionally a unit that converts to " + parameter.unit) +
           ", within the parameter's range (its current text is \"" + parameter.text + "\"), or use normalized (0..1)";
}
} // namespace

CommandFailure invalidParam (const std::string& path, const std::string& reason)
{
    return CommandFailure (ErrorCode::invalidParams, path + ": " + reason, nlohmann::json{{"path", path}});
}

std::string catalogueIds (tracktion::Engine& engine, std::optional<schema::PluginCategory> category)
{
    std::string ids;
    for (const auto& info : plugins::listPlugins (engine))
    {
        if (category && info.category != *category)
            continue;
        if (!ids.empty())
            ids += ", ";
        ids += "\"" + info.id + "\"";
    }
    return ids.empty() ? "none" : ids;
}

plugins::CatalogueEntry requireCataloguePlugin (tracktion::Engine& engine, const std::string& pluginId,
                                                schema::PluginCategory category)
{
    const bool wantInstrument = category == schema::PluginCategory::instrument;
    const std::string what = wantInstrument ? "instrument" : "effect";
    auto entry = plugins::findPlugin (engine, pluginId);
    if (!entry)
        throw invalidParam ("params.pluginId", "unknown " + what + " \"" + pluginId +
                                                   "\" (not in plugins.list; scan new VST3 plugins with "
                                                   "plugins.scan); available: " +
                                                   catalogueIds (engine, category));
    if (entry->info.category != category)
        throw invalidParam ("params.pluginId",
                            "\"" + pluginId + "\" is " + (wantInstrument ? "an effect" : "an instrument") +
                                ", not an " + what +
                                (wantInstrument ? " (use device.addEffect)" : " (use device.addInstrument)") +
                                "; available: " + catalogueIds (engine, category));
    return *entry;
}

plugins::CatalogueEntry requireAnyCataloguePlugin (tracktion::Engine& engine, const std::string& pluginId)
{
    auto entry = plugins::findPlugin (engine, pluginId);
    if (!entry)
        throw invalidParam ("params.pluginId", "unknown plugin \"" + pluginId +
                                                   "\" (not in plugins.list; scan new VST3 plugins with "
                                                   "plugins.scan); available: " +
                                                   catalogueIds (engine, std::nullopt));
    return *entry;
}

tracktion::Plugin::Ptr createDevice (tracktion::Edit& edit, const plugins::CatalogueEntry& entry)
{
    if (!entry.vst3)
    {
        const auto* type = model::findBuiltinDevice (entry.info.id);
        if (type == nullptr)
            throw std::runtime_error ("Built-in device \"" + entry.info.id + "\" is not in the device table");
        return model::createBuiltinDevice (edit, *type);
    }

    if (const auto path = entry.info.path.value_or (""); !path.empty() && !juce::File (path).exists())
        throw CommandFailure (ErrorCode::notFound,
                              "The plugin file of \"" + entry.info.name + "\" (" + entry.info.id +
                                  ") no longer exists; run plugins.scan to update the catalogue: " + path,
                              nlohmann::json{{"path", path}});
    try
    {
        return model::createVst3Device (edit, *entry.vst3);
    }
    catch (const std::runtime_error& error)
    {
        throw CommandFailure (ErrorCode::internalError, error.what(), nlohmann::json{{"pluginId", entry.info.id}});
    }
}

schema::DeviceParameter requireParameter (tracktion::Plugin& plugin, const std::string& parameterId,
                                          const std::string& path)
{
    auto parameter = model::deviceParameter (plugin, parameterId);
    if (!parameter)
        throw invalidParam (
            path, "the device has no parameter \"" + parameterId +
                      "\" (see device.listParameters); its parameters: " + model::deviceParameterIds (plugin));
    return std::move (*parameter);
}

void setParameter (tracktion::Plugin& plugin, const std::string& parameterId, std::optional<double> value,
                   std::optional<double> normalized, const std::optional<std::string>& text,
                   const std::string& pathPrefix, const std::function<std::optional<float>()>& undoFrom,
                   model::ChangeMode mode)
{
    const auto parameter = model::deviceParameter (plugin, parameterId);
    if (!parameter)
        throw std::runtime_error ("Parameter " + parameterId + " does not exist");

    const auto valuePath = pathPrefix + (text ? ".text" : ".value");
    if (int (value.has_value()) + int (normalized.has_value()) + int (text.has_value()) != 1)
        throw invalidParam (pathPrefix + ".value",
                            "give exactly one of value (plain value in the parameter's unit), normalized (0..1) or "
                            "text (e.g. \"1.2 kHz\" or a choice)");

    if (text)
    {
        const auto read = model::parameterValueForText (plugin, parameterId, *text);
        if (!read)
            throw invalidParam (valuePath, unreadableText (*parameter, *text));
        value = read->value;
        if (read->normalized)
            normalized = static_cast<double> (*read->normalized);
    }

    if (normalized)
    {
        const auto n = *normalized;
        if (!std::isfinite (n) || n < 0.0 || n > 1.0)
            throw invalidParam (pathPrefix + ".normalized", "must be from 0 to 1 (got " + number (n) + ")");
        const auto start = undoFrom && mode == model::ChangeMode::undoable ? undoFrom() : std::nullopt;
        if (!model::setDeviceParameter (plugin, parameterId, static_cast<float> (n), start, mode))
            throw std::runtime_error ("Parameter " + parameterId + " disappeared");
        return;
    }

    const auto plain = *value;
    if (!parameter->value_ || !parameter->minValue || !parameter->maxValue)
        throw invalidParam (valuePath, "parameter \"" + parameter->name +
                                           "\" has no plain value (its display text is \"" + parameter->text +
                                           "\"); use normalized (0..1)");
    const auto low = std::min (*parameter->minValue, *parameter->maxValue);
    const auto high = std::max (*parameter->minValue, *parameter->maxValue);
    if (!std::isfinite (plain) || plain < low || plain > high)
        throw invalidParam (valuePath, "must be from " + number (low) + " to " + number (high) +
                                           (parameter->unit.empty() ? "" : " " + parameter->unit) + " (got " +
                                           number (plain) + ")");
    if (!model::normalizedForPlainValue (plugin, parameterId, plain))
        throw invalidParam (valuePath,
                            "parameter \"" + parameter->name + "\" cannot be set to the plain value " + number (plain) +
                                " exactly (the device does not show the converted value as " + number (plain) +
                                (parameter->unit.empty() ? "" : " " + parameter->unit) + "); use normalized (0..1)");
    if (!model::setDeviceParameterValue (plugin, parameterId, plain, mode))
        throw std::runtime_error ("Parameter " + parameterId + " disappeared");
}

schema::DevicePreset requirePreset (tracktion::Plugin& plugin, const std::string& presetId,
                                    const std::vector<juce::File>& presetRoots, const std::string& path)
{
    constexpr std::string_view programPrefix = "program:";
    constexpr std::string_view filePrefix = "file:";
    const bool isProgram = presetId.starts_with (programPrefix);
    const bool isFile = presetId.starts_with (filePrefix);

    // Only file ids need the preset folders scanned; program ids are resolved from the plugin alone.
    const auto presets = isProgram ? model::deviceProgramPresets (plugin)
                         : isFile  ? model::devicePresetFiles (plugin, presetRoots)
                                   : std::vector<schema::DevicePreset>{};
    const auto preset =
        std::find_if (presets.begin(), presets.end(), [&presetId] (const auto& p) { return p.id == presetId; });
    if (preset != presets.end())
        return *preset;

    if (isFile)
    {
        // not_found only inside the plugin's preset folders, so the error does not tell whether some other file on
        // disk exists.
        const auto file = presetId.substr (filePrefix.size());
        const auto name = juce::String::fromUTF8 (file.c_str());
        if (juce::File::isAbsolutePath (name) && !juce::File (name).existsAsFile() &&
            model::isInDevicePresetFolders (plugin, presetRoots, juce::File (name)))
            throw CommandFailure (ErrorCode::notFound,
                                  "The preset file no longer exists: " + file + " (see device.listPresets)",
                                  nlohmann::json{{"path", file}});
    }
    std::string ids;
    for (const auto& p : model::devicePresets (plugin, presetRoots))
        ids += (ids.empty() ? "" : ", ") + ("\"" + p.id + "\" (" + p.name + ")");
    throw invalidParam (path, "the device has no preset \"" + presetId +
                                  "\" (see device.listPresets; a preset file must be in the plugin's VST3 preset "
                                  "folder and made for this plugin); its presets: " +
                                  (ids.empty() ? "none" : ids));
}
} // namespace vibe::commands::device_support
