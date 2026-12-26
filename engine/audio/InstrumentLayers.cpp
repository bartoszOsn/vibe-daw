#include "vibe/audio/InstrumentLayers.h"

#include "vibe/model/Devices.h"

#include <algorithm>
#include <optional>

namespace vibe::audio
{
namespace
{
using tracktion::graph::Node;

/** Channels of an output bus in the plugin's output buffer. */
struct BusChannels
{
    int first = 0;
    int count = 0;
};

/** Reads one output bus (or no audio) and optionally the MIDI of a node that several layers share. The output is
    stereo: a mono bus plays on both sides, of a wider one the first two channels are used. */
class LayerInputNode final : public Node
{
public:
    LayerInputNode (std::shared_ptr<Node> sharedSource, std::optional<BusChannels> busToRead, bool passMidiOn,
                    std::size_t idForNode)
        : source (std::move (sharedSource))
        , bus (busToRead)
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
        if (!bus) // the output buffer is cleared before every block
            return;
        const auto channels = static_cast<int> (input.audio.getNumChannels());
        for (int i = 0; i < 2; ++i)
            if (const auto channel = bus->first + std::min (i, bus->count - 1); channel < channels)
                choc::buffer::copy (context.buffers.audio.getChannel (static_cast<choc::buffer::ChannelCount> (i)),
                                    input.audio.getChannel (static_cast<choc::buffer::ChannelCount> (channel)));
    }

private:
    const std::shared_ptr<Node> source;
    const std::optional<BusChannels> bus;
    const bool passMidi;
    const std::size_t ownId;
    std::optional<tracktion::graph::NodeProperties> properties;
    bool prepared = false;
};

/** The channels of output bus `bus`; nullopt if the plugin has no such bus (now). */
std::optional<BusChannels> channelsOfBus (tracktion::Plugin& instrument, int bus)
{
    const auto* external = dynamic_cast<tracktion::ExternalPlugin*> (&instrument);
    auto* instance = external != nullptr ? external->getAudioPluginInstance() : nullptr;
    if (instance == nullptr || bus < 0 || bus >= instance->getBusCount (false))
        return std::nullopt;
    const auto count = instance->getChannelCountOfBus (false, bus);
    if (count == 0)
        return std::nullopt;
    return BusChannels{instance->getChannelIndexInProcessBlockBuffer (false, bus, 0), count};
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
        const auto bus =
            isOutput ? audio::channelsOfBus (device, layer->state[audio::outputBusProperty()]) : std::nullopt;
        result.emplace_back (layer, std::make_unique<audio::LayerInputNode> (
                                        deviceNode, bus, isRack, static_cast<std::size_t> (layer->itemID.getRawID())));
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
    const auto* parent = layer.getParentTrack();
    if (parent == nullptr)
        return true; // just deleted
    const auto siblings = audio::instrumentLayers (*parent);
    return std::none_of (siblings.begin(), siblings.end(), [] (const tracktion::AudioTrack* sibling)
                         { return static_cast<bool> (sibling->state[audio::layerSoloProperty()]); });
}

LayerPlayState::LayerPlayState (tracktion::AudioTrack& layerToWatch)
    : layer (&layerToWatch)
    , parentState (layerToWatch.state.getParent())
{
    parentState.addListener (this);
    update();
}

LayerPlayState::~LayerPlayState()
{
    parentState.removeListener (this);
}

void LayerPlayState::update()
{
    current.store (instrumentLayerPlays (*layer), std::memory_order_relaxed);
}

void LayerPlayState::valueTreePropertyChanged (juce::ValueTree&, const juce::Identifier& property)
{
    if (property == tracktion::IDs::mute || property == audio::layerSoloProperty())
        update();
}

void LayerPlayState::valueTreeChildAdded (juce::ValueTree& parent, juce::ValueTree&)
{
    if (parent == parentState)
        update();
}

void LayerPlayState::valueTreeChildRemoved (juce::ValueTree& parent, juce::ValueTree&, int)
{
    if (parent == parentState)
        update();
}
} // namespace vibe
