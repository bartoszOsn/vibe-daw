#include "PluginEditorCommands.h"

#include "vibe/commands/CommandDispatcher.h"
#include "vibe/commands/ParameterGestures.h"
#include "vibe/model/DeviceParameters.h"
#include "vibe/model/Devices.h"
#include "vibe/model/PluginEditors.h"

#include <string>

namespace vibe::commands
{
namespace
{
namespace sc = vibe::schema::commands;

/** The engine's editor host; not_supported when headless (no window can be shown). */
model::PluginEditorHost& requireEditorHost (CommandContext& context)
{
    auto* host = model::pluginEditorHost (context.engine());
    if (host == nullptr)
        throw CommandFailure (ErrorCode::notSupported,
                              "Plugin editor windows exist only in the Vibe DAW desktop app; this engine runs "
                              "headless and cannot show windows",
                              nlohmann::json{{"reason", "headless"}});
    return *host;
}

tracktion::Plugin& requireDevicePlugin (CommandContext& context, const std::string& deviceId)
{
    auto location = model::findDevice (context.requireProject().edit(), deviceId);
    if (!location)
        throw CommandFailure (ErrorCode::deviceNotFound, "No device with id \"" + deviceId + "\"",
                              nlohmann::json{{"deviceId", deviceId}});
    return *location->plugin;
}
} // namespace

nlohmann::json parameterGestureCommand (CommandContext& context, const model::ParameterGesture& gesture)
{
    // An automated parameter started at the value automation played, but its command value has not changed yet: undo
    // restores that one.
    auto* project = context.project();
    const auto device = project != nullptr ? model::findDevice (project->edit(), gesture.deviceId) : std::nullopt;
    if (!device || !model::parameterFollowsAutomation (*device->plugin, gesture.parameterId))
        context.noteParameterGestureStart (gesture.deviceId, gesture.parameterId, gesture.before);
    return nlohmann::json{
        {"deviceId", gesture.deviceId}, {"parameterId", gesture.parameterId}, {"normalized", gesture.after}};
}

void registerPluginEditorCommands (CommandDispatcher& dispatcher)
{
    dispatcher.registerHandler<sc::DeviceOpenEditor> (
        [] (CommandContext& context, const schema::DeviceOpenEditorParams& params)
        {
            requireEditorHost (context);
            auto& plugin = requireDevicePlugin (context, params.deviceId);
            if (const auto reason = model::editorUnavailableReason (plugin))
                throw CommandFailure (ErrorCode::notSupported,
                                      "Device \"" + params.deviceId + "\" has no editor window: " + *reason,
                                      nlohmann::json{{"reason", "no_editor"}, {"deviceId", params.deviceId}});

            const bool alreadyOpen = model::isEditorOpen (plugin);
            if (!model::openEditor (plugin))
                throw CommandFailure (ErrorCode::internalError,
                                      "The editor window of device \"" + params.deviceId +
                                          "\" could not be opened (the plugin did not create an editor, or a "
                                          "modal dialog is open)",
                                      nlohmann::json{{"deviceId", params.deviceId}});
            return schema::DeviceOpenEditorResult{params.deviceId, alreadyOpen};
        });

    dispatcher.registerHandler<sc::DeviceCloseEditor> (
        [] (CommandContext& context, const schema::DeviceCloseEditorParams& params)
        {
            requireEditorHost (context);
            auto& plugin = requireDevicePlugin (context, params.deviceId);
            return schema::DeviceCloseEditorResult{params.deviceId, model::closeEditor (plugin)};
        });
}
} // namespace vibe::commands
