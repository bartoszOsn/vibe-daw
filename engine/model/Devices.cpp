#include "vibe/model/Devices.h"

#include "vibe/audio/BuiltinSynth.h"

#include <stdexcept>

namespace vibe::model
{
const std::vector<BuiltinDeviceType>& builtinDeviceTypes()
{
    static const std::vector<BuiltinDeviceType> types{
        {"synth", audio::BuiltinSynthPlugin::xmlTypeName, true, "Synth", "Vibe DAW"},
    };
    return types;
}

const BuiltinDeviceType* findBuiltinDevice (std::string_view pluginId)
{
    for (const auto& type : builtinDeviceTypes())
        if (type.pluginId == pluginId)
            return &type;
    return nullptr;
}

std::optional<schema::Device> toSchemaDevice (tracktion::Plugin& plugin)
{
    const auto pluginType = plugin.getPluginType().toStdString();
    for (const auto& type : builtinDeviceTypes())
    {
        if (type.pluginType == pluginType)
        {
            schema::Device device;
            device.id = plugin.itemID.toString().toStdString();
            device.kind = schema::DeviceKind::builtin;
            device.pluginId = std::string (type.pluginId);
            device.name = plugin.getName().toStdString();
            return device;
        }
    }
    return std::nullopt;
}

std::vector<schema::Device> deviceList (tracktion::AudioTrack& track)
{
    std::vector<schema::Device> result;
    for (auto* plugin : track.pluginList)
        if (auto device = toSchemaDevice (*plugin))
            result.push_back (std::move (*device));
    return result;
}

tracktion::Plugin* findInstrument (tracktion::AudioTrack& track)
{
    for (auto* plugin : track.pluginList)
        if (plugin->isSynth())
            return plugin;
    return nullptr;
}

tracktion::Plugin::Ptr insertDevice (tracktion::AudioTrack& track, std::string_view pluginType, int index)
{
    const juce::String type (pluginType.data(), pluginType.size());
    auto plugin = track.edit.getPluginCache().createNewPlugin (type, {});
    if (plugin == nullptr)
        throw std::runtime_error ("Tracktion could not create a plugin of type " + std::string (pluginType));

    track.pluginList.insertPlugin (plugin, index, nullptr);
    if (track.pluginList.indexOf (plugin.get()) < 0)
        throw std::runtime_error ("Tracktion did not add the plugin to the track (plugin limit reached?)");

    return plugin;
}
} // namespace vibe::model
