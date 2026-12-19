#include "DeviceCommands.h"

#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/Devices.h"
#include "vibe/model/Tracks.h"

#include <optional>
#include <stdexcept>
#include <string>

namespace vibe::commands
{
namespace
{
namespace sc = vibe::schema::commands;

CommandFailure invalidParam (const std::string& path, const std::string& reason)
{
    return CommandFailure (ErrorCode::invalidParams, path + ": " + reason, nlohmann::json{{"path", path}});
}

std::string builtinInstrumentNames()
{
    std::string names;
    for (const auto& type : model::builtinDeviceTypes())
    {
        if (!type.instrument)
            continue;
        if (!names.empty())
            names += ", ";
        names += "\"" + std::string (type.pluginId) + "\"";
    }
    return names;
}
} // namespace

void registerDeviceCommands (CommandDispatcher& dispatcher)
{
    dispatcher.registerHandler<sc::DeviceAddInstrument> (
        [] (CommandContext& context, const schema::DeviceAddInstrumentParams& params)
        {
            auto& edit = context.requireProject().edit();

            auto* track = model::findTrack (edit, params.trackId);
            if (track == nullptr)
                throw CommandFailure (ErrorCode::trackNotFound, "No track with id \"" + params.trackId + "\"",
                                      nlohmann::json{{"trackId", params.trackId}});
            if (model::trackKind (*track) != schema::TrackKind::midi)
                throw invalidParam ("params.trackId",
                                    "track \"" + params.trackId +
                                        "\" is an audio track; instruments can only be on MIDI tracks");

            // kind: only "builtin" exists so far (the schema rejects anything else).
            const auto pluginId = params.pluginId.value_or ("synth");
            const auto* type = model::findBuiltinDevice (pluginId);
            if (type == nullptr || !type->instrument)
                throw invalidParam ("params.pluginId", "unknown built-in instrument \"" + pluginId +
                                                           "\"; available: " + builtinInstrumentNames());

            // One instrument per track: replace the current one in place.
            int index = 0;
            std::optional<std::string> replacedId;
            if (const tracktion::Plugin::Ptr previous = model::findInstrument (*track))
            {
                index = track->pluginList.indexOf (previous.get());
                replacedId = previous->itemID.toString().toStdString();
                previous->removeFromParent();
            }

            const auto plugin = model::insertDevice (*track, type->pluginType, index);
            auto device = model::toSchemaDevice (*plugin);
            if (!device)
                throw std::runtime_error ("The new instrument is not a known device");

            return schema::DeviceAddInstrumentResult{std::move (*device), replacedId};
        });
}
} // namespace vibe::commands
