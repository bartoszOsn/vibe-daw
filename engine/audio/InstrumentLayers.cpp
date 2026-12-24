#include "vibe/audio/InstrumentLayers.h"

#include "vibe/model/Devices.h"

#include <algorithm>
#include <optional>

namespace vibe::audio
{
namespace
{
using tracktion::graph::Node;

/** Reads one stereo pair (or no audio) and optionally the MIDI of a node that several layers share. */
class LayerInputNode final : public Node
{
public:
    LayerInputNode (std::shared_ptr<Node> sharedSource, std::optional<int> firstChannelToRead, bool passMidiOn,
                    std::size_t idForNode)
        : source (std::move (sharedSource))
        , firstChannel (firstChannelToRead)
        , passMidi (passMidiOn)
        , ownId (idForNode)
    {
    }

    tracktion::graph::NodeProperties getNodeProperties() override
    {
        if (properties)
            return *properties;
        auto props = source->getNodeProperties();
        props.hasAudio = true;
        props.hasMidi = passMidi;
        props.numberOfChannels = 2;
        if (props.nodeID != 0)
            tracktion::hash_combine (props.nodeID, ownId);
        // Final only now: before, the nodes in front can still get latency.
        if (prepared)
            properties = props;
        return props;
    }

    std::vector<Node*> getDirectInputNodes() override { return {source.get()}; }

    void prepareToPlay (const tracktion::graph::PlaybackInitialisationInfo&) override { prepared = true; }
    bool isReadyToProcess() override { return source->hasProcessed(); }

    void process (ProcessContext& context) override
    {
        auto input = source->getProcessedOutput();
        if (passMidi)
            context.buffers.midi.copyFrom (input.midi);
        if (!firstChannel) // the output buffer is cleared before every block
            return;
        const auto channels = input.audio.getNumChannels();
        const auto left = static_cast<choc::buffer::ChannelCount> (*firstChannel);
        for (choc::buffer::ChannelCount i = 0; i < 2 && left + i < channels; ++i)
            choc::buffer::copy (context.buffers.audio.getChannel (i), input.audio.getChannel (left + i));
    }

private:
    const std::shared_ptr<Node> source;
    const std::optional<int> firstChannel;
    const bool passMidi;
    const std::size_t ownId;
    std::optional<tracktion::graph::NodeProperties> properties;
    bool prepared = false;
};

/** The first channel of output bus `bus` in the plugin's output buffer; nullopt if the plugin has no such bus (now). */
std::optional<int> firstChannelOfBus (tracktion::Plugin& instrument, int bus)
{
    const auto* external = dynamic_cast<tracktion::ExternalPlugin*> (&instrument);
    auto* instance = external != nullptr ? external->getAudioPluginInstance() : nullptr;
    if (instance == nullptr || bus < 0 || bus >= instance->getBusCount (false) ||
        instance->getChannelCountOfBus (false, bus) == 0)
        return std::nullopt;
    return instance->getChannelIndexInProcessBlockBuffer (false, bus, 0);
}
} // namespace

const char* InstrumentRackPlugin::xmlTypeName = "vibeRack";

InstrumentRackPlugin::InstrumentRackPlugin (tracktion::PluginCreationInfo info)
    : tracktion::Plugin (info)
{
}

InstrumentRackPlugin::~InstrumentRackPlugin()
{
    notifyListenersOfDeletion();
}

const juce::Identifier& outputBusProperty()
{
    static const juce::Identifier id ("vibeOutputBus");
    return id;
}

const juce::Identifier& layerSoloProperty()
{
    static const juce::Identifier id ("vibeLayerSolo");
    return id;
}

bool isInstrumentLayer (const tracktion::Track& track)
{
    return track.isAudioTrack() && dynamic_cast<tracktion::AudioTrack*> (track.getParentTrack()) != nullptr;
}

juce::Array<tracktion::AudioTrack*> instrumentLayers (const tracktion::Track& track)
{
    if (!track.isAudioTrack())
        return {};
    return track.getAllAudioSubTracks (false);
}
} // namespace vibe::audio

namespace vibe
{
bool feedsInstrumentLayers (tracktion::Plugin& device)
{
    auto* track = device.getOwnerTrack();
    if (track == nullptr || audio::instrumentLayers (*track).isEmpty())
        return false;
    return dynamic_cast<audio::InstrumentRackPlugin*> (&device) != nullptr || model::findInstrument (*track) == &device;
}

std::vector<std::pair<tracktion::AudioTrack*, std::unique_ptr<tracktion::graph::Node>>>
makeLayerInputNodes (tracktion::Plugin& device, const std::shared_ptr<tracktion::graph::Node>& deviceNode)
{
    std::vector<std::pair<tracktion::AudioTrack*, std::unique_ptr<tracktion::graph::Node>>> result;
    const auto isRack = dynamic_cast<audio::InstrumentRackPlugin*> (&device) != nullptr;
    if (isRack && !device.isEnabled())
        return result; // a bypassed instrument is silent
    for (auto* layer : audio::instrumentLayers (*device.getOwnerTrack()))
    {
        const auto isOutput = layer->state.hasProperty (audio::outputBusProperty());
        if (isRack == isOutput)
            continue; // a layer of the other kind: not fed by this device
        const auto firstChannel =
            isOutput ? audio::firstChannelOfBus (device, layer->state[audio::outputBusProperty()]) : std::nullopt;
        result.emplace_back (
            layer, std::make_unique<audio::LayerInputNode> (deviceNode, firstChannel, isRack,
                                                            static_cast<std::size_t> (layer->itemID.getRawID())));
    }
    return result;
}

std::unique_ptr<tracktion::graph::Node>
makeLayerMidiBypassNode (const std::shared_ptr<tracktion::graph::Node>& deviceNode)
{
    return std::make_unique<audio::LayerInputNode> (deviceNode, std::nullopt, true,
                                                    static_cast<std::size_t> (0x5649424c41594552ull)); // "VIBLAYER"
}

bool instrumentLayerPlays (const tracktion::AudioTrack& layer)
{
    if (layer.isMuted (false))
        return false;
    if (static_cast<bool> (layer.state[audio::layerSoloProperty()]))
        return true;
    const auto siblings = audio::instrumentLayers (*layer.getParentTrack());
    return std::none_of (siblings.begin(), siblings.end(), [] (const tracktion::AudioTrack* sibling)
                         { return static_cast<bool> (sibling->state[audio::layerSoloProperty()]); });
}
} // namespace vibe
