#pragma once

#include "vibe/schema/Commands.h"

#include <tracktion_engine/tracktion_engine.h>

#include <vector>

namespace vibe::model
{
/**
    The layers of a track's instrument (T-138, docs/decisions/T-137.md); the signal path is in
    vibe/audio/InstrumentLayers.h.

    A rack is a device ("rack") in the instrument's place of a MIDI track. Its layers are tracktion::AudioTracks inside
    the track's state, in order. A separate output of a VST3 instrument (T-142) is such a channel too, inside the
    channel whose instrument it belongs to: the track or a rack layer. Nothing else is nested.

    A layer is a channel but no track (Tracks.h): findChannel() and displayChannels() include layers and outputs. Mixer
    functions (Mixer.h) take them; duplicateTracks() (TrackCopies.h) copies one behind the original and deleteTrack()
    removes one, with everything in it.

    Mutating functions record their changes in the Edit's UndoManager and do not validate their arguments (command
    handlers do). Message thread only.
*/

/** Most layers and outputs of one track, and of all tracks (ADR T-137-7). They do not count as tracks. */
inline constexpr int maxLayersPerTrack = 128;
inline constexpr int maxLayersPerProject = 1024;

/** True for a separate output of a VST3 instrument, false for a layer of a rack. */
[[nodiscard]] bool isPluginOutput (const tracktion::Track& layer);

/** True if the track's instrument is a rack. */
[[nodiscard]] bool hasRack (tracktion::Track& track);

/** The track a layer or output belongs to, however deep it is. */
[[nodiscard]] tracktion::AudioTrack& trackOfLayer (const tracktion::Track& layer);

/** Everything inside a track or layer in list order: each layer directly before its outputs. */
[[nodiscard]] std::vector<tracktion::AudioTrack*> allLayers (const tracktion::Track& channel);

/** The channels `layer` is ordered among, itself included: the layers of its rack, or the outputs of its plugin. */
[[nodiscard]] std::vector<tracktion::AudioTrack*> layerSiblings (const tracktion::Track& layer);

/** The layers of the track's rack. */
[[nodiscard]] std::vector<tracktion::AudioTrack*> rackLayers (const tracktion::Track& track);

/** Layers and outputs of all tracks. */
[[nodiscard]] int layerCount (tracktion::Edit& edit);

/** A layer as project.get reports it. */
[[nodiscard]] schema::Layer toSchemaLayer (tracktion::Track& layer);

/** Track.layers: allLayers() as reported. */
[[nodiscard]] std::vector<schema::Layer> layerList (tracktion::Track& track);

/** The name of a layer that gets this instrument. */
[[nodiscard]] juce::String defaultLayerName (const tracktion::Plugin& instrument);

struct NewRack
{
    tracktion::Plugin* rack = nullptr;
    tracktion::AudioTrack* layer = nullptr; ///< nullptr: the rack is empty
};

/** Puts a rack in the place of the track's instrument, which becomes its first layer, called `layerName`, with its id,
    state, automation, sidechain and separate outputs. The track has no rack yet. */
NewRack createRack (tracktion::AudioTrack& track, const juce::String& layerName);

/** Adds a layer with `instrument` (a device that is in no chain yet) to the track's rack at `index` (0..number of
    layers). */
tracktion::AudioTrack& addLayer (tracktion::AudioTrack& track, const tracktion::Plugin::Ptr& instrument,
                                 const juce::String& name, int index);

/** Moves a layer or output to `index` among its layerSiblings(). */
void moveLayer (tracktion::Track& layer, int index);
} // namespace vibe::model
