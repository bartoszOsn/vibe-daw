#pragma once

#include <tracktion_engine/tracktion_engine.h>
#include <tracktion_graph/tracktion_graph.h>

#include <functional>
#include <memory>

/**
    The signal path of sidechains (T-136, docs/decisions/T-136.md); the model is in vibe/model/Sidechain.h.

    A device's source is Tracktion's Plugin::getSidechainSourceID(). Tracktion's graph builder is patched
    (cmake/Dependencies.cmake, cmake/patches/tracktion_Sidechain.h) and calls these functions:
    - The source's signal is taken behind its devices, in front of its pre-fader sends and its fader (Tracktion: behind
      the fader), for tracks, return tracks and groups alike.
    - Mute and solo do not stop it: a muted source is still processed, and silenced behind that point.
    - The device gets its channel's signal on its main input bus and the source's on its sidechain bus, aligned by
      latency compensation. Behind the device there are two channels again.

    A layer of an instrument (T-137) is a tracktion::Track inside a track; nothing here asks what kind of track it gets.
    All functions: message thread. The nodes they make follow the rules of the audio thread.
*/
namespace vibe
{
/** True if a device of the Edit (the master's included) listens to `track`. */
[[nodiscard]] bool isSidechainSource (const tracktion::Track& track);

/** True if any device of the Edit has a source. */
[[nodiscard]] bool usesSidechains (tracktion::Edit& edit);

/** True if the signal for sidechains is taken in front of `plugin` in this list: `list` belongs to a source, and
    `plugin` is the first of its sends and fader. */
[[nodiscard]] bool isSidechainTapPoint (tracktion::PluginList& list, tracktion::Plugin& plugin);

/** True if `plugin` can take a sidechain signal now (it is loaded and has such an input). */
[[nodiscard]] bool canTakeSidechain (tracktion::Plugin& plugin);

/** True if `plugin` can take a sidechain signal and has a source. */
[[nodiscard]] bool hasSidechainInput (tracktion::Plugin& plugin);

/** Puts a stereo signal on the plugin's main input bus and passes MIDI on. */
[[nodiscard]] std::unique_ptr<tracktion::graph::Node> makeMainInputNode (tracktion::Plugin& plugin,
                                                                         std::unique_ptr<tracktion::graph::Node> input);

/** Puts a stereo signal on the plugin's sidechain bus, without its MIDI. */
[[nodiscard]] std::unique_ptr<tracktion::graph::Node>
makeSidechainInputNode (tracktion::Plugin& plugin, std::unique_ptr<tracktion::graph::Node> source);

/** The plugin's main output as stereo, if hasSidechainInput(): its buffer still holds the sidechain signal in further
    channels. Otherwise, and for an instrument whose outputs are layers (T-137), which need all of them, returns
    `output`. */
[[nodiscard]] std::unique_ptr<tracktion::graph::Node>
makeSidechainOutputNode (tracktion::Plugin& plugin, std::unique_ptr<tracktion::graph::Node> output);

/**
    Says, block by block on the audio thread, whether `track` has to play for a sidechain although mute or solo silences
    it. Empty if never. That is the case while a group around it is a source (or a rendered group) and silent, unless
    the track itself or a group between them is muted: a muted track is not part of its group's sum. The same goes for
    a layer in its track, which a neighbour's solo silences too. (While the group is heard, its sum is what is
    heard, also with a solo inside it.) `contents`: asks for the track's clips and devices, which also play if the track
    itself is a source (or a rendered track).
*/
[[nodiscard]] std::function<bool()> playsForSidechain (tracktion::Track& track, bool contents);

/** In a render copy of the project. On the state of a track or group: the render lists it, so it is heard although it
   is muted, but its mute still keeps it out of the group around it and silences its sends, as in the mix. */
[[nodiscard]] const juce::Identifier& renderedTrackProperty();
[[nodiscard]] bool isRenderedTrack (const tracktion::Track& track);

/** On the state of the Edit: only the tracks with renderedTrackProperty() are heard (maybe none). */
[[nodiscard]] const juce::Identifier& onlyRenderedTracksProperty();
[[nodiscard]] bool rendersOnlySomeTracks (tracktion::Edit& edit);
} // namespace vibe
