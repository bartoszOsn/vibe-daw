#include "vibe/audio/Sidechain.h"

#include "vibe/audio/BuiltinEffects.h"
#include "vibe/audio/InstrumentLayers.h"
#include "vibe/audio/TrackFader.h"

#include <algorithm>
#include <optional>
#include <utility>
#include <vector>

namespace vibe
{
namespace
{
using tracktion::graph::Node;

/** Channels of a bus in a plugin's buffer. */
struct Bus
{
    int first = 0;
    int count = 0;
};

struct SidechainLayout
{
    Bus mainInput;
    Bus sidechain;
    int mainOutputs = 2;
};

/** nullopt: the plugin takes no sidechain signal (now). */
std::optional<SidechainLayout> layoutOf (tracktion::Plugin& plugin)
{
    if (dynamic_cast<audio::BuiltinCompressorPlugin*> (&plugin) != nullptr)
        return SidechainLayout{{0, 2}, {audio::BuiltinCompressorPlugin::firstSidechainChannel, 2}, 2};

    const auto* external = dynamic_cast<tracktion::ExternalPlugin*> (&plugin);
    auto* instance = external != nullptr ? external->getAudioPluginInstance() : nullptr;
    // Input bus 0 is the main input. Tracktion switches on every bus when it loads a plugin.
    if (instance == nullptr || instance->getBusCount (true) < 2)
        return std::nullopt;
    const auto inputBus = [instance] (int index) -> Bus
    {
        const auto count = instance->getChannelCountOfBus (true, index);
        return {count > 0 ? instance->getChannelIndexInProcessBlockBuffer (true, index, 0) : 0, count};
    };
    const SidechainLayout layout{inputBus (0), inputBus (1), instance->getMainBusNumOutputChannels()};
    return layout.sidechain.count > 0 ? std::optional (layout) : std::nullopt;
}

/** One input, with its channels moved: each output channel is the mean of up to two input channels. */
class ChannelMapNode final : public Node
{
public:
    /** Output channel -> the input channels it gets; {} = silence. */
    using Map = std::vector<std::vector<int>>;

    ChannelMapNode (std::unique_ptr<Node> inputNode, Map channelMap, bool passMidiOn)
        : input (std::move (inputNode))
        , map (std::move (channelMap))
        , passMidi (passMidiOn)
    {
    }

    tracktion::graph::NodeProperties getNodeProperties() override
    {
        auto properties = input->getNodeProperties();
        properties.hasMidi = passMidi && properties.hasMidi;
        properties.numberOfChannels = static_cast<int> (map.size());
        if (properties.nodeID != 0)
        {
            tracktion::hash_combine (properties.nodeID, static_cast<std::size_t> (0x5649424d4150ull)); // "VIBMAP"
            for (const auto& sources : map)
                for (const auto channel : sources)
                    tracktion::hash_combine (properties.nodeID, channel);
        }
        return properties;
    }

    std::vector<Node*> getDirectInputNodes() override { return {input.get()}; }
    bool isReadyToProcess() override { return input->hasProcessed(); }

    void process (ProcessContext& context) override
    {
        const auto source = input->getProcessedOutput();
        if (passMidi)
            context.buffers.midi.copyFrom (source.midi);

        // The output buffer is cleared before every block. An unconnected return node has no channels.
        const auto available = static_cast<int> (source.audio.getNumChannels());
        for (std::size_t i = 0; i < map.size(); ++i)
        {
            auto* destination = context.buffers.audio.getIterator (static_cast<choc::buffer::ChannelCount> (i)).sample;
            const auto gain = map[i].size() > 1 ? 1.0f / static_cast<float> (map[i].size()) : 1.0f;
            for (const auto channel : map[i])
                if (channel < available)
                    juce::FloatVectorOperations::addWithMultiply (
                        destination,
                        source.audio.getIterator (static_cast<choc::buffer::ChannelCount> (channel)).sample, gain,
                        static_cast<int> (source.audio.getNumFrames()));
        }
    }

private:
    const std::unique_ptr<Node> input;
    const Map map;
    const bool passMidi;
};

/** Stereo onto a bus: a mono bus gets the mean of both sides (as Tracktion does for a mono plugin), a wider one has the
    signal on its first two channels. */
ChannelMapNode::Map stereoOnBus (Bus bus)
{
    ChannelMapNode::Map map (static_cast<std::size_t> (std::max (2, bus.first + bus.count)));
    const auto first = static_cast<std::size_t> (bus.first);
    if (bus.count == 1)
        map[first] = {0, 1};
    else if (bus.count > 1)
    {
        map[first] = {0};
        map[first + 1] = {1};
    }
    return map;
}
} // namespace

bool isSidechainSource (const tracktion::Track& track)
{
    const auto plugins = track.edit.getPluginCache().getPlugins();
    return std::any_of (plugins.begin(), plugins.end(), [&track] (const tracktion::Plugin* plugin)
                        { return plugin->getSidechainSourceID() == track.itemID; });
}

bool usesSidechains (tracktion::Edit& edit)
{
    const auto plugins = edit.getPluginCache().getPlugins();
    return std::any_of (plugins.begin(), plugins.end(),
                        [] (const tracktion::Plugin* plugin) { return plugin->getSidechainSourceID().isValid(); });
}

bool isSidechainTapPoint (tracktion::PluginList& list, tracktion::Plugin& plugin)
{
    const auto isBehindDevices = [] (const tracktion::Plugin* candidate)
    {
        return dynamic_cast<const audio::TrackFaderPlugin*> (candidate) != nullptr ||
               dynamic_cast<const tracktion::AuxSendPlugin*> (candidate) != nullptr;
    };
    const auto* owner = list.getOwnerTrack();
    if (owner == nullptr || !isBehindDevices (&plugin))
        return false;
    for (const auto* candidate : list)
        if (isBehindDevices (candidate))
            return candidate == &plugin && isSidechainSource (*owner);
    return false;
}

bool canTakeSidechain (tracktion::Plugin& plugin)
{
    return layoutOf (plugin).has_value();
}

bool hasSidechainInput (tracktion::Plugin& plugin)
{
    return plugin.getSidechainSourceID().isValid() && canTakeSidechain (plugin);
}

std::unique_ptr<Node> makeMainInputNode (tracktion::Plugin& plugin, std::unique_ptr<Node> input)
{
    const auto layout = layoutOf (plugin).value_or (SidechainLayout{});
    return std::make_unique<ChannelMapNode> (std::move (input), stereoOnBus (layout.mainInput), true);
}

std::unique_ptr<Node> makeSidechainInputNode (tracktion::Plugin& plugin, std::unique_ptr<Node> source)
{
    const auto layout = layoutOf (plugin).value_or (SidechainLayout{});
    return std::make_unique<ChannelMapNode> (std::move (source), stereoOnBus (layout.sidechain), false);
}

std::unique_ptr<Node> makeSidechainOutputNode (tracktion::Plugin& plugin, std::unique_ptr<Node> output)
{
    if (!hasSidechainInput (plugin) || feedsInstrumentLayers (plugin)) // layers read all output buses (T-137)
        return output;
    const auto mono = layoutOf (plugin)->mainOutputs == 1;
    return std::make_unique<ChannelMapNode> (std::move (output), ChannelMapNode::Map{{0}, {mono ? 0 : 1}}, true);
}

std::function<bool()> playsForSidechain (tracktion::Track& track, bool contents)
{
    const auto isTapped = [] (const tracktion::Track& t) { return isSidechainSource (t) || isRenderedTrack (t); };
    if (contents && isTapped (track))
        return [] { return true; };

    // The track and everything around it, from the inside out, and which of these are sources (or rendered).
    struct Channel
    {
        tracktion::Track::Ptr track;
        std::shared_ptr<const LayerPlayState> layer; ///< set for a layer of an instrument

        /** Whether it is part of the sum of what is around it. */
        [[nodiscard]] bool playsInParent() const { return layer != nullptr ? layer->plays() : !track->isMuted (false); }
    };
    const auto channelOf = [] (tracktion::Track& t) -> Channel
    {
        if (audio::isInstrumentLayer (t))
            return {&t, std::make_shared<const LayerPlayState> (dynamic_cast<tracktion::AudioTrack&> (t))};
        return {&t, nullptr};
    };
    std::vector<Channel> path{channelOf (track)};
    std::vector<std::size_t> sources; // indexes into path
    for (auto* around = track.getParentTrack(); around != nullptr; around = around->getParentTrack())
    {
        path.push_back (channelOf (*around));
        if (isTapped (*around))
            sources.push_back (path.size() - 1);
    }
    if (sources.empty())
        return {};

    return [path = std::move (path), sources = std::move (sources)]
    {
        std::size_t checked = 0;
        for (const auto source : sources)
        {
            for (; checked < source; ++checked)
                if (!path[checked].playsInParent())
                    return false;
            if (!path[source].track->shouldBePlayed())
                return true;
        }
        return false;
    };
}

const juce::Identifier& renderedTrackProperty()
{
    static const juce::Identifier property ("vibeRendered");
    return property;
}

bool isRenderedTrack (const tracktion::Track& track)
{
    return track.state.hasProperty (renderedTrackProperty());
}

const juce::Identifier& onlyRenderedTracksProperty()
{
    static const juce::Identifier property ("vibeOnlyRendered");
    return property;
}

bool rendersOnlySomeTracks (tracktion::Edit& edit)
{
    return edit.state.hasProperty (onlyRenderedTracksProperty());
}
} // namespace vibe
