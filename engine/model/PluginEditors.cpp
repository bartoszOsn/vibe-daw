#include "vibe/model/PluginEditors.h"

#include "vibe/model/DeviceParameters.h"
#include "vibe/model/Devices.h"

#include <algorithm>
#include <utility>

namespace vibe::model
{
PluginEditorHost* pluginEditorHost (tracktion::Engine& engine) noexcept
{
    return dynamic_cast<PluginEditorHost*> (&engine.getUIBehaviour());
}

std::optional<std::string> editorUnavailableReason (tracktion::Plugin& plugin)
{
    auto* external = dynamic_cast<tracktion::ExternalPlugin*> (&plugin);
    if (external == nullptr)
        return std::string ("built-in devices have no editor window; use device.listParameters and "
                            "device.setParameter");
    if (external->getAudioPluginInstance() == nullptr)
        return std::string ("the plugin is not loaded (its file is missing or failed to load)");
    return std::nullopt;
}

juce::String editorWindowTitle (tracktion::Plugin& plugin)
{
    const auto device = toSchemaDevice (plugin);
    const auto deviceName = device ? juce::String::fromUTF8 (device->name.c_str()) : plugin.getName();
    juce::String trackName ("Master");
    if (const auto* track = plugin.getOwnerTrack())
        trackName = track->getName();
    return trackName + " - " + deviceName;
}

bool isEditorOpen (tracktion::Plugin& plugin)
{
    return plugin.windowState != nullptr && plugin.windowState->isWindowShowing();
}

bool openEditor (tracktion::Plugin& plugin)
{
    if (plugin.windowState == nullptr)
        return false;
    if (isEditorOpen (plugin))
    {
        plugin.windowState->pluginWindow->toFront (true);
        return true;
    }
    // Tracktion asks the engine's UIBehaviour (PluginEditorHost::createPluginWindow) for the window and owns it.
    plugin.showWindowExplicitly();
    return isEditorOpen (plugin);
}

bool closeEditor (tracktion::Plugin& plugin)
{
    if (!isEditorOpen (plugin))
        return false;
    plugin.windowState->closeWindowExplicitly();
    return true;
}

ParameterGestureWatcher::ParameterGestureWatcher (tracktion::Plugin& watchedPlugin, Callback onGestureEnd)
    : plugin (watchedPlugin)
    , deviceId (plugin.itemID.toString().toStdString())
    , callback (std::move (onGestureEnd))
{
    for (auto& parameter : hostedDeviceParameters (plugin))
    {
        watched.push_back (Watched{std::move (parameter.id), parameter.parameter, std::nullopt, std::nullopt});
        watched.back().parameter->addListener (this);
    }
}

ParameterGestureWatcher::~ParameterGestureWatcher()
{
    for (auto& entry : watched)
        entry.parameter->removeListener (this);
}

ParameterGestureWatcher::Watched* ParameterGestureWatcher::findWatched (int parameterIndex)
{
    const auto entry = std::find_if (watched.begin(), watched.end(), [parameterIndex] (const Watched& w)
                                     { return w.parameter->getParameterIndex() == parameterIndex; });
    return entry != watched.end() ? &*entry : nullptr;
}

void ParameterGestureWatcher::parameterValueChanged (int parameterIndex, float newValue)
{
    // Also called on the audio thread, when the plugin's processor changes a parameter: not the user's drag.
    if (!juce::MessageManager::existsAndIsCurrentThread())
        return;
    if (auto* entry = findWatched (parameterIndex); entry != nullptr && entry->gestureStart.has_value())
        entry->lastReported = std::clamp (newValue, 0.0f, 1.0f);
}

void ParameterGestureWatcher::parameterGestureChanged (int parameterIndex, bool gestureIsStarting)
{
    if (!juce::MessageManager::existsAndIsCurrentThread())
        return;

    auto* entry = findWatched (parameterIndex);
    if (entry == nullptr)
        return;

    const auto value = std::clamp (entry->parameter->getValue(), 0.0f, 1.0f);
    if (gestureIsStarting)
    {
        if (!entry->gestureStart.has_value()) // nested begin calls: keep the first start
            entry->gestureStart = value;
        return;
    }

    // An end without a begin (some plugins send only performEdit + endEdit) has no start: nothing to record.
    auto before = std::exchange (entry->gestureStart, std::nullopt);
    auto after = std::optional<float> (value);
    const auto lastReported = std::exchange (entry->lastReported, std::nullopt);
    if (!before.has_value())
        return;
    // T-211: automation sets the parameter again during the drag, so the plugin's values at both ends can be played
    // ones. The drag changes the command value to the last value that the plugin reported.
    if (const auto commandValue = commandValueUnderAutomation (plugin, entry->id))
    {
        before = commandValue;
        after = lastReported;
    }
    if (!after.has_value() || juce::exactlyEqual (*before, *after) || !callback)
        return;
    callback (ParameterGesture{deviceId, entry->id, *before, *after});
}
} // namespace vibe::model
