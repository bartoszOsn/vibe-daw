#include "ChannelSupport.h"

#include "vibe/audio/InstrumentLayers.h"
#include "vibe/model/Layers.h"
#include "vibe/model/Tracks.h"

namespace vibe::commands::channel_support
{
CommandFailure noSuchTrack (tracktion::Edit& edit, const std::string& id, const std::string& path)
{
    if (const auto* layer = model::findChannel (edit, id); layer != nullptr && audio::isInstrumentLayer (*layer))
    {
        const auto& track = model::trackOfLayer (*layer);
        return {ErrorCode::invalidParams,
                path + ": \"" + id + "\" is a layer of track \"" + track.getName().toStdString() + "\" (id \"" +
                    track.itemID.toString().toStdString() + "\"); this command takes tracks only",
                nlohmann::json{{"path", path}}};
    }
    return {ErrorCode::trackNotFound, "No track with id \"" + id + "\"", nlohmann::json{{"trackId", id}}};
}

tracktion::Track& requireTrack (tracktion::Edit& edit, const std::string& id, const std::string& path)
{
    if (auto* track = model::findTrack (edit, id))
        return *track;
    throw noSuchTrack (edit, id, path);
}

tracktion::Track& requireChannel (tracktion::Edit& edit, const std::string& id)
{
    if (auto* channel = model::findChannel (edit, id))
        return *channel;
    throw CommandFailure (ErrorCode::trackNotFound, "No track or layer with id \"" + id + "\"",
                          nlohmann::json{{"trackId", id}});
}
} // namespace vibe::commands::channel_support
