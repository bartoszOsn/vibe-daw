#pragma once

#include <tracktion_engine/tracktion_engine.h>
#include <tracktion_graph/tracktion_graph.h>

#include <atomic>
#include <memory>
#include <utility>
#include <vector>

namespace vibe::audio
{
/**
    Layers of a track's instrument (T-137, docs/decisions/T-137.md): the signal path. The model is in
    vibe/model/Layers.h (T-138).

    A layer is a tracktion::AudioTrack whose state is a child of the state of the MIDI track it belongs to. It has what
    every channel has (devices, fader, sends, mute, automation), but no clips and no output of its own. It is not a
    track for the commands: model::displayTracks() leaves it out, model::displayChannels() has it. Two kinds:
    - a layer of a rack: gets the notes that arrive at the track's rack (InstrumentRackPlugin) and holds its own
      instrument;
    - a plugin output (outputBusProperty()): gets the audio of one output bus of the track's instrument. A rack layer
      whose own instrument has several outputs can hold plugin outputs too, inside its state; a plugin output holds
      nothing further.

    The sum of the layers takes the place of the instrument's output in the track's chain. Tracktion's graph builder is
    patched for that (cmake/Dependencies.cmake, T-137) and calls the functions in namespace vibe below.
*/

/** The rack: silent itself, it marks the place of the layers in the track's chain. */
class InstrumentRackPlugin final : public tracktion::Plugin
{
public:
    explicit InstrumentRackPlugin (tracktion::PluginCreationInfo info);
    ~InstrumentRackPlugin() override;

    InstrumentRackPlugin (const InstrumentRackPlugin&) = delete;
    InstrumentRackPlugin& operator= (const InstrumentRackPlugin&) = delete;

    /** Plugin type stored in the Edit ("vibeRack"). */
    static const char* xmlTypeName;
    static const char* getPluginName() { return "Instrument Rack"; }

    juce::String getName() const override { return getPluginName(); }
    juce::String getPluginType() override { return xmlTypeName; }
    juce::String getShortName (int) override { return "Rack"; }
    juce::String getSelectableDescription() override { return getPluginName(); }

    bool takesMidiInput() override { return true; }
    bool takesAudioInput() override { return false; }
    bool isSynth() override { return true; }
    bool producesAudioWhenNoAudioInput() override { return true; }
    bool canBeAddedToRack() override { return false; }
    int getNumOutputChannelsGivenInputs (int) override { return 2; }

    void initialise (const tracktion::PluginInitialisationInfo&) override {}
    void deinitialise() override {}
    void applyToBuffer (const tracktion::PluginRenderContext&) override {}
};

/** On a layer's state: the index of the instrument's output bus it plays (0 = main). A layer without it is a rack
    layer. */
[[nodiscard]] const juce::Identifier& outputBusProperty();

/** On a layer's state: its solo. Not Tracktion's solo property: a soloed layer silences the other layers of its track,
    not the other tracks. */
[[nodiscard]] const juce::Identifier& layerSoloProperty();

/** True for a layer; every other tracktion::AudioTrack is at the top level or in a group. */
[[nodiscard]] bool isInstrumentLayer (const tracktion::Track& track);

/** The layers of a track, or the plugin outputs of a rack layer, in order. */
[[nodiscard]] juce::Array<tracktion::AudioTrack*> instrumentLayers (const tracktion::Track& track);
} // namespace vibe::audio

namespace vibe
{
// Called by the patched graph builder and AudioTrack::isTrackAudible, on the message thread.

/** Whether the layers of its track get their signal from `device`. */
[[nodiscard]] bool feedsInstrumentLayers (tracktion::Plugin& device);

/** The layers fed by `device`, each with the node that its device chain starts from. `deviceNode` plays the device. */
[[nodiscard]] std::vector<std::pair<tracktion::AudioTrack*, std::unique_ptr<tracktion::graph::Node>>>
makeLayerInputNodes (tracktion::Plugin& device, const std::shared_ptr<tracktion::graph::Node>& deviceNode);

/** The MIDI (and no audio) of `deviceNode`, for the devices behind the instrument. */
[[nodiscard]] std::unique_ptr<tracktion::graph::Node>
makeLayerMidiBypassNode (const std::shared_ptr<tracktion::graph::Node>& deviceNode);

/** Whether mute and solo within its track let `layer` play. */
[[nodiscard]] bool instrumentLayerPlays (const tracktion::AudioTrack& layer);

/** instrumentLayerPlays(), kept up to date for the audio thread, which cannot walk the layers itself. Made, changed and
    destroyed on the message thread. */
class LayerPlayState final : private juce::ValueTree::Listener
{
public:
    explicit LayerPlayState (tracktion::AudioTrack& layerToWatch);
    ~LayerPlayState() override;

    LayerPlayState (const LayerPlayState&) = delete;
    LayerPlayState& operator= (const LayerPlayState&) = delete;

    /** Any thread. */
    [[nodiscard]] bool plays() const noexcept { return current.load (std::memory_order_relaxed); }

private:
    void update();
    void valueTreePropertyChanged (juce::ValueTree&, const juce::Identifier& property) override;
    void valueTreeChildAdded (juce::ValueTree& parent, juce::ValueTree&) override;
    void valueTreeChildRemoved (juce::ValueTree& parent, juce::ValueTree&, int) override;

    const tracktion::AudioTrack::Ptr layer;
    juce::ValueTree parentState;
    std::atomic<bool> current{true};
};
} // namespace vibe
