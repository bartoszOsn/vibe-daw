// Vibe DAW patch (T-137), see cmake/Dependencies.cmake. Pasted into the anonymous namespace of Tracktion's
// playback/graph/tracktion_EditNodeBuilder.cpp (hence no include guard or namespace); it is not #included anywhere.
//
// The layers of a track's instrument (engine/include/vibe/audio/InstrumentLayers.h): each layer's devices and fader run
// on the signal it gets from the instrument's node, then all layers are summed. The SummingNode delays every input to
// the latency of the slowest one. A layer passes no MIDI on, otherwise the track's effects would get every note once
// per layer; they get the instrument's MIDI once, from the bypass. As a track, a layer can be the source of a sidechain.

std::unique_ptr<tracktion::graph::Node> createInstrumentLayersNode (Plugin& device, std::unique_ptr<Node> deviceNode,
                                                                    tracktion::graph::PlayHeadState& playHeadState,
                                                                    const CreateNodeParams& params)
{
    const std::shared_ptr<Node> shared (std::move (deviceNode));
    auto sum = std::make_unique<tracktion::graph::SummingNode>();
    sum->setDoubleProcessingPrecision (device.edit.engine.getPropertyStorage().getProperty (SettingID::use64Bit, false));
    sum->addInput (vibe::makeLayerMidiBypassNode (shared));

    for (auto& [layer, input] : vibe::makeLayerInputNodes (device, shared))
    {
        auto muteState = std::make_unique<TrackMuteState> (*layer, false, false);
        auto node = createPluginNodeForTrack (*layer, *muteState, std::move (input), playHeadState, params);
        if (isSidechainSource (*layer))
            node = makeNode<SendNode> (std::move (node), getSidechainBusID (layer->itemID));
        node = makeNode<TrackMutingNode> (std::move (muteState), std::move (node), false);
        sum->addInput (makeNode<ChannelRemappingNode> (std::move (node), std::vector<std::pair<int, int>> { { 0, 0 }, { 1, 1 } }, false));
    }

    return sum;
}

