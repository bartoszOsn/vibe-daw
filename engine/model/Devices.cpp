#include "vibe/model/Devices.h"

#include "vibe/audio/BuiltinDrumSynth.h"
#include "vibe/audio/BuiltinEffects.h"
#include "vibe/audio/BuiltinSynth.h"
#include "vibe/audio/InstrumentLayers.h"
#include "vibe/audio/Sidechain.h"
#include "vibe/audio/TrackFader.h"
#include "vibe/model/Master.h"
#include "vibe/model/Mixer.h"
#include "vibe/model/Sampler.h"
#include "vibe/model/Sidechain.h"
#include "vibe/model/Tracks.h"

#include <array>
#include <stdexcept>

namespace vibe::model
{
namespace
{
/** A hosted VST3 plugin; also one whose file is missing (its format is then unknown). Other formats (e.g. an AU
    plugin in a foreign Edit on macOS) are not devices. */
tracktion::ExternalPlugin* vst3PluginOf (tracktion::Plugin& plugin)
{
    auto* external = dynamic_cast<tracktion::ExternalPlugin*> (&plugin);
    if (external == nullptr)
        return nullptr;
    const auto& format = external->desc.pluginFormatName;
    return format.isEmpty() || format == "VST3" ? external : nullptr;
}

std::string toStd (const juce::String& text)
{
    return text.toStdString();
}

/** The bus layout as Tracktion stores it in a plugin's IDs::layout property: a copy of the private
    createBusesLayoutProperty() in tracktion_ExternalPlugin.cpp (v3.2.0; re-check on Tracktion upgrades, T-040 AC2
    fails with a JUCE assertion if the format drifts). */
juce::MemoryBlock busesLayoutProperty (const juce::AudioProcessor::BusesLayout& layout)
{
    namespace IDs = tracktion::IDs;
    const auto busList = [] (const juce::Array<juce::AudioChannelSet>& buses, const juce::Identifier& type)
    {
        juce::ValueTree list (type);
        for (int i = 0; i < buses.size(); ++i)
        {
            const auto& set = buses.getReference (i);
            juce::ValueTree bus (IDs::BUS);
            bus.setProperty (IDs::index, i, nullptr);
            bus.setProperty (IDs::layout, set.isDisabled() ? "disabled" : set.getSpeakerArrangementAsString(), nullptr);
            list.appendChild (bus, nullptr);
        }
        return list;
    };

    juce::MemoryBlock block;
    if (layout.inputBuses.isEmpty() && layout.outputBuses.isEmpty())
        return block;

    juce::ValueTree tree (IDs::LAYOUT);
    // Tracktion adds an invalid tree for a side without buses, which appendChild ignores.
    if (!layout.inputBuses.isEmpty())
        tree.appendChild (busList (layout.inputBuses, IDs::INPUTS), nullptr);
    if (!layout.outputBuses.isEmpty())
        tree.appendChild (busList (layout.outputBuses, IDs::OUTPUTS), nullptr);
    juce::MemoryOutputStream stream (block, false);
    tree.writeToStream (stream);
    return block;
}

// T-046: readable ids of the EQ's parameters (Tracktion's EqualiserPlugin ids), in Tracktion's order.
constexpr std::array<BuiltinParameterId, 12> eqParameterIds{{
    {"lowShelfFreq", "Low-pass freq", "Hz", schema::ParameterType::frequency},
    {"lowShelfGain", "Low-pass gain", "dB"},
    {"lowShelfQ", "Low-pass Q", ""},
    {"mid1Freq", "Mid freq 1", "Hz", schema::ParameterType::frequency},
    {"mid1Gain", "Mid gain 1", "dB"},
    {"mid1Q", "Mid Q 1", ""},
    {"mid2Freq", "Mid freq 2", "Hz", schema::ParameterType::frequency},
    {"mid2Gain", "Mid gain 2", "dB"},
    {"mid2Q", "Mid Q 2", ""},
    {"highShelfFreq", "High-pass freq", "Hz", schema::ParameterType::frequency},
    {"highShelfGain", "High-pass gain", "dB"},
    {"highShelfQ", "High-pass Q", ""},
}};
} // namespace

const std::vector<BuiltinDeviceType>& builtinDeviceTypes()
{
    static const std::vector<BuiltinDeviceType> types{
        {"synth", audio::BuiltinSynthPlugin::xmlTypeName, true, "Synth", "Vibe DAW", {}, synthPresets()},
        // T-045: Vibe's lock-free sampler (BuiltinSampler.h).
        {samplerPluginId, audio::BuiltinSamplerPlugin::xmlTypeName, true, "Sampler", "Vibe DAW"},
        // T-144, its kits: T-145.
        {drumSynthPluginId,
         audio::BuiltinDrumSynthPlugin::xmlTypeName,
         true,
         "Drum Synth",
         "Vibe DAW",
         {},
         drumSynthPresets()},
        {rackPluginId, audio::InstrumentRackPlugin::xmlTypeName, true, "Instrument Rack", "Vibe DAW", {}, {}, false},
        // T-046 built-in effects.
        {"eq", audio::BuiltinEqPlugin::xmlTypeName, false, "EQ", "Vibe DAW", eqParameterIds},
        {"compressor", audio::BuiltinCompressorPlugin::xmlTypeName, false, "Compressor", "Vibe DAW"},
        {"reverb", audio::BuiltinReverbPlugin::xmlTypeName, false, "Reverb", "Vibe DAW"},
        {"delay", audio::BuiltinDelayPlugin::xmlTypeName, false, "Delay", "Vibe DAW"},
        {"chorus", audio::BuiltinChorusPlugin::xmlTypeName, false, "Chorus", "Vibe DAW"},
        {"filter", audio::BuiltinFilterPlugin::xmlTypeName, false, "Filter", "Vibe DAW"},
    };
    return types;
}

const BuiltinDeviceType* builtinDeviceTypeOf (tracktion::Plugin& plugin)
{
    const auto pluginType = plugin.getPluginType().toStdString();
    for (const auto& type : builtinDeviceTypes())
        if (type.pluginType == pluginType)
            return &type;
    return nullptr;
}

const BuiltinDeviceType* findBuiltinDevice (std::string_view pluginId)
{
    for (const auto& type : builtinDeviceTypes())
        if (type.pluginId == pluginId)
            return &type;
    return nullptr;
}

std::string vst3PluginId (int uniqueId)
{
    return "vst3:" + toStd (juce::String::toHexString (uniqueId).toLowerCase().paddedLeft ('0', 8));
}

bool isDevice (tracktion::Plugin& plugin)
{
    return builtinDeviceTypeOf (plugin) != nullptr || vst3PluginOf (plugin) != nullptr;
}

std::optional<schema::Device> toSchemaDevice (tracktion::Plugin& plugin)
{
    schema::Device device;
    if (const auto* type = builtinDeviceTypeOf (plugin))
    {
        device.kind = schema::DeviceKind::builtin;
        device.pluginId = std::string (type->pluginId);
    }
    else if (const auto* external = vst3PluginOf (plugin))
    {
        device.kind = schema::DeviceKind::vst3;
        device.pluginId = vst3PluginId (external->desc.uniqueId);
    }
    else
    {
        return std::nullopt;
    }
    device.id = toStd (plugin.itemID.toString());
    device.name = toStd (plugin.getName());
    device.bypassed = isDeviceBypassed (plugin);
    if (auto* sampler = asSampler (plugin))
        if (auto hash = samplerSoundsHash (*sampler); !hash.empty())
            device.soundsHash = std::move (hash);
    if (canTakeSidechain (plugin)) // T-136
        device.supportsSidechain = true;
    if (const auto* source = sidechainSourceOf (plugin))
        device.sidechainSourceTrackId = toStd (source->itemID.toString());
    return device;
}

std::vector<tracktion::Plugin*> devicePlugins (tracktion::PluginList& plugins)
{
    std::vector<tracktion::Plugin*> result;
    for (auto* plugin : plugins)
        if (isDevice (*plugin))
            result.push_back (plugin);
    return result;
}

std::vector<tracktion::Plugin*> devicePlugins (tracktion::Track& track)
{
    return devicePlugins (track.pluginList);
}

std::vector<schema::Device> deviceList (tracktion::PluginList& plugins)
{
    std::vector<schema::Device> result;
    for (auto* plugin : devicePlugins (plugins))
        if (auto device = toSchemaDevice (*plugin))
            result.push_back (std::move (*device));
    return result;
}

std::vector<schema::Device> deviceList (tracktion::Track& track)
{
    return deviceList (track.pluginList);
}

bool isInstrumentDevice (tracktion::Plugin& plugin)
{
    if (const auto* type = builtinDeviceTypeOf (plugin))
        return type->instrument;
    if (auto* external = vst3PluginOf (plugin))
        return external->isSynth();
    return false;
}

tracktion::Plugin* findInstrument (tracktion::Track& track)
{
    for (auto* plugin : devicePlugins (track))
        if (isInstrumentDevice (*plugin))
            return plugin;
    return nullptr;
}

std::optional<DeviceLocation> findDevice (tracktion::Edit& edit, std::string_view deviceId)
{
    const auto wanted = juce::String::fromUTF8 (deviceId.data(), static_cast<int> (deviceId.size()));
    if (wanted.isEmpty())
        return std::nullopt;
    const auto search = [&wanted] (tracktion::PluginList& plugins, tracktion::Track* track,
                                   std::string trackId) -> std::optional<DeviceLocation>
    {
        const auto devices = devicePlugins (plugins);
        for (std::size_t i = 0; i < devices.size(); ++i)
            if (devices[i]->itemID.toString() == wanted)
                return DeviceLocation{track, devices[i], static_cast<int> (i), &plugins, std::move (trackId)};
        return std::nullopt;
    };

    for (auto* track : displayChannels (edit))
        if (auto found = search (track->pluginList, track, track->itemID.toString().toStdString()))
            return found;
    return search (edit.getMasterPluginList(), nullptr, std::string (masterId));
}

tracktion::Plugin::Ptr createBuiltinDevice (tracktion::Edit& edit, const BuiltinDeviceType& type)
{
    const juce::String pluginType (type.pluginType.data(), type.pluginType.size());
    auto plugin = edit.getPluginCache().createNewPlugin (pluginType, {});
    if (plugin == nullptr)
        throw std::runtime_error ("Tracktion could not create a plugin of type " + std::string (type.pluginType));
    return plugin;
}

tracktion::Plugin::Ptr createVst3Device (tracktion::Edit& edit, const juce::PluginDescription& description)
{
    auto plugin = edit.getPluginCache().createNewPlugin (tracktion::ExternalPlugin::create (edit.engine, description));
    auto* external = dynamic_cast<tracktion::ExternalPlugin*> (plugin.get());
    if (external == nullptr)
        throw std::runtime_error ("Tracktion could not create a VST3 plugin for " + toStd (description.name));
    // Instances are created synchronously on Windows and Linux (Tracktion loads only AUs asynchronously).
    if (external->getAudioPluginInstance() == nullptr)
    {
        auto error = external->getLoadError();
        throw std::runtime_error ("Could not load the VST3 plugin \"" + toStd (description.name) +
                                  "\": " + toStd (error.isEmpty() ? juce::String ("unknown error") : error));
    }

    // The new plugin's state has no bus layout yet; insertDevice() flushes one through the UndoManager. Undoing
    // that would remove the property, and Tracktion then applies an empty layout to the loaded plugin (JUCE
    // assertion in AudioProcessor::setBusesLayout). Store the current layout first, outside the undo history.
    storeBusLayoutOutsideUndo (*plugin);
    return plugin;
}

namespace
{
/** The hosted plugin instance of `plugin`, or nullptr if it is not a (loaded) tracktion::ExternalPlugin. */
juce::AudioPluginInstance* hostedInstanceOf (tracktion::Plugin& plugin)
{
    auto* external = dynamic_cast<tracktion::ExternalPlugin*> (&plugin);
    return external != nullptr ? external->getAudioPluginInstance() : nullptr;
}

void writeBusLayout (juce::AudioPluginInstance& instance, juce::ValueTree& target)
{
    // Same value as ExternalPlugin::flushBusesLayoutToValueTree() writes, so that flush records nothing for it.
    // Tracktion's listener on IDs::layout applies the stored layout only if it differs from the plugin's, which
    // it does not here.
    const auto layout = busesLayoutProperty (instance.getBusesLayout());
    // (Neither call notifies listeners if nothing changes.)
    if (layout.getSize() > 0)
        target.setProperty (tracktion::IDs::layout, layout, nullptr);
    else
        target.removeProperty (tracktion::IDs::layout, nullptr);
}

void writeProgramAndChunk (juce::AudioPluginInstance& instance, juce::ValueTree& target)
{
    // The properties ExternalPlugin::restorePluginStateFromValueTree() reads, written as
    // ExternalPlugin::flushPluginStateToValueTree() writes them, but without undo actions.
    if (instance.getNumPrograms() > 0)
        target.setProperty (tracktion::IDs::programNum, instance.getCurrentProgram(), nullptr);

    juce::MemoryBlock chunk;
    instance.suspendProcessing (true);
    instance.getStateInformation (chunk);
    instance.suspendProcessing (false);
    if (chunk.getSize() > 0)
        target.setProperty (tracktion::IDs::state, chunk.toBase64Encoding(), nullptr);
    else
        target.removeProperty (tracktion::IDs::state, nullptr);
}
} // namespace

void storeBusLayoutOutsideUndo (tracktion::Plugin& plugin)
{
    if (auto* instance = hostedInstanceOf (plugin))
        writeBusLayout (*instance, plugin.state);
}

void writeCommandValues (tracktion::Plugin& plugin, juce::ValueTree target, juce::UndoManager* undoManager)
{
    const auto hosted = dynamic_cast<tracktion::ExternalPlugin*> (&plugin) != nullptr;
    juce::MemoryOutputStream stream;
    for (const auto* parameter : plugin.getAutomatableParameters())
        if ((hosted && parameter->hasAutomationPoints()) ||
            !juce::exactlyEqual (parameter->getCurrentValue(), parameter->getCurrentExplicitValue()))
        {
            stream.writeString (parameter->paramID);
            stream.writeFloat (parameter->getCurrentExplicitValue());
        }
    stream.flush();
    if (stream.getDataSize() > 0)
        target.setProperty (tracktion::IDs::parameters, stream.getMemoryBlock(), undoManager);
    else
        target.removeProperty (tracktion::IDs::parameters, undoManager);
}

void writeCurrentPluginState (tracktion::Plugin& plugin, juce::ValueTree target)
{
    if (auto* instance = hostedInstanceOf (plugin))
    {
        writeBusLayout (*instance, target);
        writeProgramAndChunk (*instance, target);
        writeCommandValues (plugin, target, nullptr);
    }
}

void insertDevice (tracktion::PluginList& plugins, const tracktion::Plugin::Ptr& plugin, int deviceIndex)
{
    // Plugin-list index: in front of the device currently at deviceIndex, or, when appending, in front of the
    // track's sends and fader (T-048: devices, pre-fader sends, fader, post-fader sends; ADR-057); at the end if the
    // list has none of them yet (a fader is appended after it later).
    const auto devices = devicePlugins (plugins);
    int listIndex = -1;
    if (deviceIndex >= 0 && deviceIndex < static_cast<int> (devices.size()))
    {
        listIndex = plugins.indexOf (devices[static_cast<std::size_t> (deviceIndex)]);
    }
    else
    {
        for (int i = 0; i < plugins.size(); ++i)
        {
            auto* candidate = plugins[i];
            if (dynamic_cast<audio::TrackFaderPlugin*> (candidate) != nullptr ||
                dynamic_cast<tracktion::AuxSendPlugin*> (candidate) != nullptr)
            {
                listIndex = i;
                break;
            }
        }
    }

    plugins.insertPlugin (plugin, listIndex, nullptr);
    if (plugins.indexOf (plugin.get()) < 0)
        throw std::runtime_error ("Tracktion did not add the plugin to the device chain (plugin limit reached?)");

    // ExternalPlugin::flushPluginStateToValueTree() writes the plugin's description, state chunk and bus layout
    // through the Edit's UndoManager. Write them now, as part of the command's undo step, so that undo + redo
    // of the insertion recreates the plugin with its state. (project.save flushes again but leaves no undo
    // actions, see saveProject.)
    if (vst3PluginOf (*plugin) != nullptr)
        plugin->flushPluginStateToValueTree();
}

void insertDevice (tracktion::Track& track, const tracktion::Plugin::Ptr& plugin, int deviceIndex)
{
    insertDevice (track.pluginList, plugin, deviceIndex);
}

void storePluginStateOutsideUndo (tracktion::Plugin& plugin)
{
    writeCurrentPluginState (plugin, plugin.state);
}

void removeDevice (tracktion::Plugin& plugin)
{
    // T-138: the layers of a rack and the separate outputs of a plugin go with it.
    if (auto* track = plugin.getOwnerTrack(); track != nullptr && findInstrument (*track) == &plugin)
        for (auto* layer : audio::instrumentLayers (*track))
            deleteTrack (plugin.edit, *layer);

    // A hosted plugin's state is written into its tree only on flushes, so the tree may still hold the state from
    // insertion. Store the current state first, outside the undo history: undoing the removal then brings the
    // plugin back as it was when it was removed. (Inside this command's undo step the write would be undone
    // together with the removal.)
    storePluginStateOutsideUndo (plugin);
    plugin.removeFromParent();
}

void moveDevice (tracktion::PluginList& plugins, tracktion::Plugin& plugin, int deviceIndex)
{
    const auto devices = devicePlugins (plugins);
    jassert (deviceIndex >= 0 && deviceIndex < static_cast<int> (devices.size()));
    auto* target = devices[static_cast<std::size_t> (deviceIndex)];
    if (target == &plugin)
        return;

    // juce::ValueTree::moveChild puts the child at the target's tree index, i.e. just before the target when
    // moving up and just after it when moving down: exactly device position deviceIndex either way.
    // Project's PluginOrderWatcher rebuilds the playback graph (Tracktion ignores child order changes).
    auto parent = plugin.state.getParent();
    parent.moveChild (parent.indexOf (plugin.state), parent.indexOf (target->state),
                      &plugins.getEdit().getUndoManager());
}

void moveDevice (tracktion::Track& track, tracktion::Plugin& plugin, int deviceIndex)
{
    moveDevice (track.pluginList, plugin, deviceIndex);
}

bool isDeviceBypassed (tracktion::Plugin& plugin)
{
    return !plugin.isEnabled();
}

void setDeviceBypassed (tracktion::Plugin& plugin, bool bypassed)
{
    // Plugin::enabled is a CachedValue on IDs::enabled with the Edit's UndoManager; the Edit rebuilds the
    // playback graph when it changes.
    if (isDeviceBypassed (plugin) != bypassed)
        plugin.setEnabled (!bypassed);
}
} // namespace vibe::model
