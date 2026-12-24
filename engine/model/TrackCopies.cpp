#include "vibe/model/TrackCopies.h"

#include "vibe/model/Devices.h"
#include "vibe/model/Sends.h"
#include "vibe/model/TrackInputs.h"
#include "vibe/model/Tracks.h"

#include <algorithm>
#include <functional>
#include <stdexcept>

namespace vibe::model
{
namespace
{
namespace IDs = tracktion::IDs;

bool isListed (const std::vector<tracktion::Track*>& tracks, const tracktion::Track* track)
{
    return std::find (tracks.begin(), tracks.end(), track) != tracks.end();
}

/** Calls `visit` with the matching nodes of a tree and its copy. */
void visitBoth (const juce::ValueTree& original, juce::ValueTree copy,
                const std::function<void (const juce::ValueTree&, juce::ValueTree&)>& visit)
{
    jassert (original.getNumChildren() == copy.getNumChildren());
    visit (original, copy);
    for (int i = 0; i < original.getNumChildren(); ++i)
        visitBoth (original.getChild (i), copy.getChild (i), visit);
}

/** Brings the state of `plugin` in a copied tree up to date, as saving the project does for the plugin's own state
    (tracktion::ExternalPlugin::flushPluginStateToValueTree), but without touching the original. */
void writeCurrentState (tracktion::Plugin& plugin, juce::ValueTree& target)
{
    writeCurrentPluginState (plugin, target);

    // AutomatableEditItem::saveChangedParametersToState(): the values set by commands, where automation plays others.
    juce::MemoryOutputStream stream;
    for (const auto* parameter : plugin.getAutomatableParameters())
        if (!juce::exactlyEqual (parameter->getCurrentValue(), parameter->getCurrentExplicitValue()))
        {
            stream.writeString (parameter->paramID);
            stream.writeFloat (parameter->getCurrentExplicitValue());
        }
    stream.flush();
    if (stream.getDataSize() > 0)
        target.setProperty (IDs::parameters, stream.getMemoryBlock(), nullptr);
    else
        target.removeProperty (IDs::parameters, nullptr);
}

/** The state for a copy of `track` (see duplicateTracks()), not part of the Edit yet. Adds old and new ids to `newIds`.
 */
juce::ValueTree copiedState (tracktion::Track& track, tracktion::EditItemID::IDMap& newIds)
{
    auto& edit = track.edit;
    auto state = track.state.createCopy();
    visitBoth (track.state, state,
               [&edit] (const juce::ValueTree& original, juce::ValueTree& copy)
               {
                   if (copy.hasType (IDs::PLUGIN))
                       if (const auto plugin = edit.getPluginCache().getPluginFor (original))
                           writeCurrentState (*plugin, copy);
                   if (copy.hasType (IDs::TRACK))
                       removeArmState (copy);
               });

    tracktion::EditItemID::remapIDs (state, nullptr, edit, &newIds);
    // remapIDs() also replaces a parameter id that happens to equal the id of an item in the track (hosted plugins
    // have numeric parameter ids); the automation curve would lose its parameter.
    visitBoth (track.state, state,
               [] (const juce::ValueTree& original, juce::ValueTree& copy)
               {
                   if (original.hasProperty (IDs::paramID))
                       copy.setProperty (IDs::paramID, original[IDs::paramID], nullptr);
               });

    // Return tracks are never inside a group.
    if (trackKind (track) == schema::TrackKind::return_)
        for (auto child : state)
            if (child.hasType (IDs::PLUGIN) &&
                child[IDs::type].toString() == juce::String (tracktion::AuxReturnPlugin::xmlTypeName))
                child.setProperty (IDs::busNum, unusedReturnBusNumber (edit), nullptr);
    return state;
}

/** T-136: devices in a copy listen to the copy of their source if it was copied too, else to the same source.
   Tracktion's remapIDs() leaves sidechain sources alone. */
void remapSidechains (juce::ValueTree copy, const tracktion::EditItemID::IDMap& newIds, juce::UndoManager& undoManager)
{
    if (copy.hasProperty (IDs::sidechainSourceID))
        if (const auto found = newIds.find (tracktion::EditItemID::fromProperty (copy, IDs::sidechainSourceID));
            found != newIds.end())
            found->second.setProperty (copy, IDs::sidechainSourceID, &undoManager);
    for (const auto& child : copy)
        remapSidechains (child, newIds, undoManager);
}
} // namespace

std::vector<tracktion::Track*> outermostTracks (tracktion::Edit& edit, const std::vector<tracktion::Track*>& tracks)
{
    std::vector<tracktion::Track*> result;
    for (auto* track : displayTracks (edit))
    {
        auto* group = parentGroup (*track);
        while (group != nullptr && !isListed (tracks, group))
            group = parentGroup (*group);
        if (group == nullptr && isListed (tracks, track))
            result.push_back (track);
    }
    return result;
}

std::vector<tracktion::Track*> withGroupContents (tracktion::Edit& edit, const std::vector<tracktion::Track*>& tracks)
{
    std::vector<tracktion::Track*> result;
    for (auto* track : displayTracks (edit))
        if (std::any_of (tracks.begin(), tracks.end(),
                         [track] (tracktion::Track* listed) { return track == listed || track->isAChildOf (*listed); }))
            result.push_back (track);
    return result;
}

std::vector<tracktion::Track*> duplicateTracks (tracktion::Edit& edit, const std::vector<tracktion::Track*>& tracks)
{
    std::vector<tracktion::Track*> copies;
    tracktion::EditItemID::IDMap newIds;
    for (auto* track : tracks)
    {
        auto parent = track->state.getParent();
        // Behind the last listed track with this parent and the copies that are already there.
        auto preceding = track->state;
        for (auto* other : tracks)
            if (other->state.getParent() == parent)
                preceding = other->state;
        for (auto* copy : copies)
            if (copy->state.getParent() == parent)
                preceding = copy->state;

        const auto inserted = edit.insertTrack (copiedState (*track, newIds), parent, preceding, nullptr);
        if (inserted == nullptr)
            throw std::runtime_error ("Tracktion did not create the track (track limit reached?)");
        copies.push_back (inserted.get());
    }
    for (const auto* copy : copies)
        remapSidechains (copy->state, newIds, edit.getUndoManager());
    return copies;
}
} // namespace vibe::model
