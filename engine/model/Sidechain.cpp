#include "vibe/model/Sidechain.h"

#include "vibe/audio/InstrumentLayers.h"
#include "vibe/model/Mixer.h"
#include "vibe/model/Sends.h"
#include "vibe/model/Tracks.h"

#include <functional>
#include <set>
#include <vector>

namespace vibe::model
{
namespace
{
/** Where a channel's output goes: the track or layer it is a layer of, the group it is in, or the master (nullptr). */
tracktion::Track* channelAround (const tracktion::Track& track)
{
    return audio::isInstrumentLayer (track) ? track.getParentTrack() : parentGroup (track);
}

/** Calls `visit` with every plugin of the Edit and its channel. */
void visitPlugins (tracktion::Edit& edit, const std::function<void (tracktion::Plugin&, tracktion::Track*)>& visit)
{
    for (auto* track : displayChannels (edit))
        for (auto* plugin : track->pluginList)
            visit (*plugin, track);
    for (auto* plugin : edit.getMasterPluginList())
        visit (*plugin, nullptr);
}

/** The channels that get the signal of `track` directly. */
std::vector<tracktion::Track*> destinationsOf (tracktion::Track& track)
{
    std::vector<tracktion::Track*> result{channelAround (track)};
    for (auto* plugin : track.pluginList)
        if (const auto* send = dynamic_cast<tracktion::AuxSendPlugin*> (plugin))
            if (auto* returnTrack = findReturnTrack (track.edit, send->busNumber.get()))
                result.push_back (returnTrack);
    visitPlugins (track.edit,
                  [&] (const tracktion::Plugin& plugin, tracktion::Track* channel)
                  {
                      if (plugin.getSidechainSourceID() == track.itemID)
                          result.push_back (channel);
                  });
    return result;
}
} // namespace

tracktion::Track* findSidechainSource (tracktion::Edit& edit, std::string_view channelId)
{
    return findTrack (edit, channelId);
}

tracktion::Track* sidechainSourceOf (tracktion::Plugin& device)
{
    const auto id = device.getSidechainSourceID();
    return id.isValid() ? findSidechainSource (device.edit, id.toString().toStdString()) : nullptr;
}

void setSidechainSource (tracktion::Plugin& device, tracktion::Track* source)
{
    if (device.getSidechainSourceID() == (source != nullptr ? source->itemID : tracktion::EditItemID()))
        return;
    auto* undoManager = &device.edit.getUndoManager();
    if (source == nullptr)
    {
        device.state.removeProperty (tracktion::IDs::sidechainSourceID, undoManager);
        return;
    }
    (void)ensureFader (*source); // the signal is taken in front of it
    source->itemID.setProperty (device.state, tracktion::IDs::sidechainSourceID, undoManager);
}

void removeSidechainsFrom (tracktion::Edit& edit, const tracktion::Track& source)
{
    visitPlugins (edit,
                  [&source] (tracktion::Plugin& plugin, tracktion::Track*)
                  {
                      if (plugin.getSidechainSourceID() == source.itemID)
                          setSidechainSource (plugin, nullptr);
                  });
}

void removeInvalidSidechains (tracktion::Edit& edit)
{
    visitPlugins (edit,
                  [] (tracktion::Plugin& plugin, tracktion::Track* channel)
                  {
                      if (!plugin.getSidechainSourceID().isValid())
                          return;
                      if (auto* source = sidechainSourceOf (plugin);
                          source == nullptr || signalReaches (channel, source))
                          setSidechainSource (plugin, nullptr);
                  });
}

bool signalReaches (tracktion::Track* from, tracktion::Track* to)
{
    std::set<tracktion::Track*> seen{from};
    std::vector<tracktion::Track*> open{from};
    while (!open.empty())
    {
        auto* channel = open.back();
        open.pop_back();
        if (channel == to)
            return true;
        if (channel != nullptr) // the master's output goes to no channel
            for (auto* next : destinationsOf (*channel))
                if (seen.insert (next).second)
                    open.push_back (next);
    }
    return false;
}
} // namespace vibe::model
