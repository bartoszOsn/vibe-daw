// Vibe DAW patch (T-136), see cmake/Dependencies.cmake. Pasted into the anonymous namespace of Tracktion's
// playback/graph/tracktion_EditNodeBuilder.cpp (hence no include guard or namespace); it is not #included anywhere.
// What the functions of namespace vibe do: engine/include/vibe/audio/Sidechain.h.

/** Behind a source's devices, in front of its pre-fader sends and its fader: the signal for the sidechains. A source is
    processed also while mute or solo silences it, so from here on it has to be muted. Not
    if a render lists it: then it is heard at vibeRenderedTrackTap(), and AuxSendNode silences its sends. */
std::unique_ptr<Node> vibeSidechainTap (Track& source, std::unique_ptr<Node> node)
{
    node = makeNode<SendNode> (std::move (node), getSidechainBusID (source.itemID));
    if (vibe::isRenderedTrack (source))
        return node;

    return makeNode<TrackMutingNode> (std::make_unique<TrackMuteState> (source, false, false), std::move (node), false);
}

/** The input of a device with a sidechain source: the channel's signal and the source's, each on its input bus. The
    SummingNode delays the earlier of the two, so they are aligned. */
std::unique_ptr<Node> vibeSidechainInput (Plugin& plugin, std::unique_ptr<Node> node)
{
    if (! vibe::hasSidechainInput (plugin))
        return node;

    auto source = makeNode<ReturnNode> (getSidechainBusID (plugin.getSidechainSourceID()),
                                        std::make_optional (static_cast<size_t> (plugin.itemID.getRawID())));
    return makeSummingNode ({ vibe::makeMainInputNode (plugin, std::move (node)).release(),
                              vibe::makeSidechainInputNode (plugin, std::move (source)).release() });
}

/** Finds the sends of all return nodes before Tracktion computes any latency. Otherwise a node in front of a return that
    is still without its sends would keep the latency it had then, and a chain of sidechains would not be aligned. */
void vibeConnectReturns (Edit& edit, Node& root)
{
    if (! vibe::usesSidechains (edit))
        return;

    TransformCache cache;
    const auto nodes = getNodes (root, VertexOrdering::postordering);

    for (auto* node : nodes)
        if (auto* returnNode = dynamic_cast<ReturnNode*> (node))
        {
            Node::TransformOptions options { root, nodes, cache, false };
            returnNode->transform (options);
        }
}

/** Renders of single tracks (engine/analysis/AnalysisRender.cpp): only the output of these tracks is heard, the others
    are there for the sidechains. It is taken in front of the node that mutes the track, so a muted one is heard here,
    but still not in the group around it. */
constexpr int vibeRenderedTracksBusID = 0x56524e44;

std::unique_ptr<Node> vibeRenderedTrackTap (Track& track, std::unique_ptr<Node> node)
{
    if (! vibe::isRenderedTrack (track))
        return node;

    return makeNode<SendNode> (std::move (node), vibeRenderedTracksBusID);
}

std::unique_ptr<Node> vibeOnlyRenderedTracks (Edit& edit, std::unique_ptr<Node> node)
{
    if (! vibe::rendersOnlySomeTracks (edit))
        return node;

    return makeNode<ReturnNode> (makeNode<SinkNode> (std::move (node)), vibeRenderedTracksBusID);
}

