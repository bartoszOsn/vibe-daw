#include "vibe/analysis/AnalysisRender.h"

#include "vibe/Paths.h"
#include "vibe/analysis/OfflineRender.h"
#include "vibe/audio/Sidechain.h"
#include "vibe/model/Devices.h"
#include "vibe/model/Master.h"
#include "vibe/model/Project.h"
#include "vibe/model/Sends.h"
#include "vibe/model/Sidechain.h"
#include "vibe/model/Tracks.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <memory>
#include <set>

namespace vibe::analysis
{
namespace
{
AnalysisRenderResult failure (AnalysisRenderError error, std::string message)
{
    AnalysisRenderResult result;
    result.error = error;
    result.message = std::move (message);
    return result;
}

/** All PLUGIN nodes below `tree`, by their EditItemID (IDs::id). */
void collectPluginNodes (const juce::ValueTree& tree, std::map<juce::String, juce::ValueTree>& nodes)
{
    for (auto child : tree)
    {
        if (child.hasType (tracktion::IDs::PLUGIN))
            nodes.emplace (child.getProperty (tracktion::IDs::id).toString(), child);
        collectPluginNodes (child, nodes);
    }
}

bool isTrackState (const juce::ValueTree& state)
{
    return state.hasType (tracktion::IDs::TRACK) || state.hasType (tracktion::IDs::FOLDERTRACK);
}

/** The tracks and groups of `ids` below `parent`, in display order; not those inside another one of them. */
void collectTargets (const juce::ValueTree& parent, const std::set<juce::String>& ids,
                     std::vector<juce::ValueTree>& targets)
{
    for (const auto child : parent)
    {
        if (!isTrackState (child))
            continue;
        if (ids.count (child.getProperty (tracktion::IDs::id).toString()) > 0)
            targets.push_back (child);
        else
            collectTargets (child, ids, targets);
    }
}

/** The bus of a return track, or -1. */
int returnBusOf (tracktion::Track& track)
{
    auto* audioTrack = dynamic_cast<tracktion::AudioTrack*> (&track);
    return audioTrack != nullptr ? model::returnBusNumber (*audioTrack) : -1;
}

/** What a render of single tracks needs of the project. */
struct NeededTracks
{
    std::set<juce::String> tracks;      ///< the rendered tracks and what their sidechains need, with all in the groups
    std::set<juce::String> returnBuses; ///< of return tracks that a sidechain needs, so their sends stay
};

/** T-136: a rendered track sounds as in the mix, so what its devices listen to has to play too, though unheard: the
    source and everything its signal is made of. */
class NeededTracksFinder
{
public:
    explicit NeededTracksFinder (tracktion::Edit& editToSearch)
        : edit (editToSearch)
    {
    }

    /** `asSource`: a return track plays what is sent to it (rendered itself it is silent, T-078). */
    void add (tracktion::Track& track, bool asSource)
    {
        const auto isNew = needed.tracks.insert (track.itemID.toString()).second;
        const auto bus = returnBusOf (track);
        if (asSource && bus >= 0 && needed.returnBuses.insert (juce::String (bus)).second)
            for (auto* sender : model::displayTracks (edit))
                if (model::findSend (*sender, bus) != nullptr)
                    add (*sender, true);
        if (!isNew)
            return;
        for (auto* plugin : track.pluginList)
            if (auto* source = model::sidechainSourceOf (*plugin))
                add (*source, true);
        for (auto* inside : model::trackWithContents (track))
            if (inside != &track)
                add (*inside, asSource);
    }

    [[nodiscard]] const NeededTracks& result() const noexcept { return needed; }

private:
    tracktion::Edit& edit;
    NeededTracks needed;
};

/** Takes the needed tracks and groups below `parent` out of it, in display order; those of a needed group stay in it.
    One that leaves a muted group (`inMutedGroup`: `parent` or a group around it is muted) gets the mute itself, as the
    group silences its sends in the mix. The rest of what a group does (fader, devices, their automation) comes behind
   the sends of its tracks, so it can be left out. */
void takeNeededTracks (juce::ValueTree parent, const NeededTracks& needed, std::vector<juce::ValueTree>& taken,
                       bool inMutedGroup = false)
{
    for (int i = 0; i < parent.getNumChildren();)
    {
        auto child = parent.getChild (i);
        if (isTrackState (child) && needed.tracks.count (child.getProperty (tracktion::IDs::id).toString()) > 0)
        {
            parent.removeChild (i, nullptr);
            if (inMutedGroup)
                child.setProperty (tracktion::IDs::mute, true, nullptr);
            taken.push_back (child);
            continue;
        }
        if (isTrackState (child))
            takeNeededTracks (child, needed, taken,
                              inMutedGroup || static_cast<bool> (child.getProperty (tracktion::IDs::mute, false)));
        ++i;
    }
}

/** Removes the solo flags of a track or group and of everything in it, and the sends that no sidechain needs. */
void removeSendsAndSolo (juce::ValueTree track, const NeededTracks& needed)
{
    track.setProperty (tracktion::IDs::solo, false, nullptr);
    track.setProperty (tracktion::IDs::soloIsolate, false, nullptr);
    for (int i = track.getNumChildren(); --i >= 0;)
    {
        const auto child = track.getChild (i);
        if (isTrackState (child))
            removeSendsAndSolo (child, needed);
        else if (child.hasType (tracktion::IDs::PLUGIN) &&
                 child.getProperty (tracktion::IDs::type).toString() == tracktion::AuxSendPlugin::xmlTypeName &&
                 needed.returnBuses.count (child.getProperty (tracktion::IDs::busNum).toString()) == 0)
            track.removeChild (i, nullptr);
    }
}

/**
    Reduces a copied Edit state to a render of the given tracks and groups (EditItemIDs) as they go into the group
   around them or the master. Every track that is not `needed` is removed, needed ones leave a group that is not needed.
   All lose their solo and the sends that no sidechain needs. Only the given ones are heard
   (vibe::renderedTrackProperty()), also if they are muted. Every track keeps its mute (also that of a group it
   leaves), so what a group plays, also as a source, does not depend on what is listed; a track listed with its group is
   not added twice (T-122, T-123). The master plugins are dropped: the render leaves out the master chain anyway, this
   avoids instantiating them.
*/
void keepOnlyTracks (juce::ValueTree& state, const std::set<juce::String>& keep, const NeededTracks& needed)
{
    std::vector<juce::ValueTree> targets;
    collectTargets (state, keep, targets);
    for (auto& target : targets)
        target.setProperty (vibe::renderedTrackProperty(), true, nullptr);
    state.setProperty (vibe::onlyRenderedTracksProperty(), true, nullptr);

    std::vector<juce::ValueTree> taken;
    takeNeededTracks (state, needed, taken);
    for (int i = state.getNumChildren(); --i >= 0;)
        if (isTrackState (state.getChild (i)))
            state.removeChild (i, nullptr);
    for (auto& track : taken)
    {
        removeSendsAndSolo (track, needed);
        state.appendChild (track, nullptr);
    }
    state.getOrCreateChildWithName (tracktion::IDs::MASTERPLUGINS, nullptr).removeAllChildren (nullptr);
}

/**
    Writes each hosted plugin's current layout, program and chunk into its node in `state` (a copy of the Edit's
    state): the live tree may hold older hosted-plugin state than the running instances (ADR-063: chunks are flushed
    only on save). Only plugins whose node is still in `state` are read, so live plugins on tracks a track render
    left out (and the master's) are not touched. The live tree is only read.
*/
void writeCurrentPluginStates (tracktion::Edit& edit, juce::ValueTree& state)
{
    std::map<juce::String, juce::ValueTree> nodes;
    collectPluginNodes (state, nodes);
    for (auto* plugin : tracktion::getAllPlugins (edit, true))
        if (const auto node = nodes.find (plugin->itemID.toString()); node != nodes.end())
            model::writeCurrentPluginState (*plugin, node->second);
}

/** A temporary Edit for a render, built from a copy of the project's state: the project (tree, undo history, dirty
    flag, playback) is never touched. `keep`: only these tracks (keepOnlyTracks()); nullptr = everything. */
std::unique_ptr<tracktion::Edit> createRenderCopy (tracktion::Edit& edit, const std::set<juce::String>* keep)
{
    auto state = edit.state.createCopy();
    if (keep != nullptr)
    {
        NeededTracksFinder finder (edit);
        auto heard = *keep;
        for (auto* track : model::displayTracks (edit))
        {
            const auto id = track->itemID.toString();
            if (heard.count (id) == 0)
                continue;
            finder.add (*track, false);
            // Without its senders a return is silent (T-078). It can be here with them, but only for a sidechain.
            if (returnBusOf (*track) >= 0)
                heard.erase (id);
        }
        keepOnlyTracks (state, heard, finder.result());
    }
    writeCurrentPluginStates (edit, state);

    tracktion::Edit::Options editOptions{edit.engine, state, tracktion::ProjectItemID::createNewID (0)};
    editOptions.role = tracktion::Edit::forRendering;
    editOptions.editFileRetriever = edit.editFileRetriever; // relative audio paths resolve as in the project
    editOptions.filePathResolver = edit.filePathResolver;
    editOptions.numAudioTracks = 0;
    editOptions.defaultMasterVolumedB = model::newProjectMasterVolumeDb; // only if the state has none
    return tracktion::Edit::createEdit (std::move (editOptions));
}

/** Deletes a file when it goes out of scope (the temporary WAV). */
struct DeleteOnExit
{
    juce::File file;
    ~DeleteOnExit()
    {
        if (file != juce::File{})
            file.deleteFile();
    }
};
} // namespace

std::unique_ptr<tracktion::Edit> createTracksEdit (model::Project& project, const std::vector<std::string>& trackIds)
{
    JUCE_ASSERT_MESSAGE_THREAD

    std::set<juce::String> keep;
    for (const auto& id : trackIds)
        keep.insert (juce::String (id));
    return createRenderCopy (project.edit(), &keep);
}

AnalysisRenderResult renderForAnalysis (model::Project& project, const AnalysisTarget& target, double startBeat,
                                        double endBeat, const AnalysisRenderOptions& options)
{
    JUCE_ASSERT_MESSAGE_THREAD

    auto& edit = project.edit();

    // Target.
    std::set<juce::String> keep;
    if (target.kind == AnalysisTarget::Kind::tracks)
    {
        if (target.trackIds.empty())
            return failure (AnalysisRenderError::invalidTarget, "No tracks to render");
        for (const auto& id : target.trackIds)
        {
            auto* track = model::findTrack (edit, id);
            if (track == nullptr)
                return failure (AnalysisRenderError::invalidTarget, "Unknown track id: " + id);
            keep.insert (track->itemID.toString());
        }
    }

    // Range (beats on the song timeline, converted with the project's tempo map).
    if (!std::isfinite (startBeat) || !std::isfinite (endBeat) || startBeat < 0.0 || endBeat <= startBeat)
        return failure (AnalysisRenderError::invalidRange, "Invalid beat range: need 0 <= start < end");

    // Render settings (renderToWav would refuse them too, but as a render failure).
    if (!(options.sampleRate >= minAnalysisSampleRate && options.sampleRate <= maxAnalysisSampleRate))
        return failure (AnalysisRenderError::invalidArgument,
                        "Unsupported sample rate: " + std::to_string (options.sampleRate));
    if (options.blockSize < minAnalysisBlockSize || options.blockSize > maxAnalysisBlockSize)
        return failure (AnalysisRenderError::invalidArgument,
                        "Unsupported block size: " + std::to_string (options.blockSize));

    const auto& tempo = edit.tempoSequence;
    const tracktion::TimeRange range (tempo.toTime (tracktion::BeatPosition::fromBeats (startBeat)),
                                      tempo.toTime (tracktion::BeatPosition::fromBeats (endBeat)));
    if (std::llround (range.getLength().inSeconds() * options.sampleRate) < 1)
        return failure (AnalysisRenderError::invalidRange, "The range is shorter than one sample");
    if (range.getLength().inSeconds() > maxAnalysisRangeSeconds)
        return failure (AnalysisRenderError::invalidRange,
                        "The range is longer than " + std::to_string (static_cast<int> (maxAnalysisRangeSeconds)) +
                            " seconds");

    const auto copy = createRenderCopy (edit, target.kind == AnalysisTarget::Kind::tracks ? &keep : nullptr);
    if (copy == nullptr)
        return failure (AnalysisRenderError::renderFailed, "Cannot create the render copy of the project");

    const auto useMasterPlugins = target.kind == AnalysisTarget::Kind::master;
    return renderEditForAnalysis (*copy, range, options, useMasterPlugins);
}

AnalysisRenderResult renderEditForAnalysis (tracktion::Edit& edit, tracktion::TimeRange range,
                                            const AnalysisRenderOptions& options, bool useMasterPlugins)
{
    JUCE_ASSERT_MESSAGE_THREAD

    if (!(options.sampleRate >= minAnalysisSampleRate && options.sampleRate <= maxAnalysisSampleRate))
        return failure (AnalysisRenderError::invalidArgument,
                        "Unsupported sample rate: " + std::to_string (options.sampleRate));
    if (options.blockSize < minAnalysisBlockSize || options.blockSize > maxAnalysisBlockSize)
        return failure (AnalysisRenderError::invalidArgument,
                        "Unsupported block size: " + std::to_string (options.blockSize));
    if (std::llround (range.getLength().inSeconds() * options.sampleRate) < 1)
        return failure (AnalysisRenderError::invalidRange, "The range is shorter than one sample");
    if (range.getLength().inSeconds() > maxAnalysisRangeSeconds)
        return failure (AnalysisRenderError::invalidRange,
                        "The range is longer than " + std::to_string (static_cast<int> (maxAnalysisRangeSeconds)) +
                            " seconds");

    // Output file: kept where the caller wants it, else a uniquely named temporary file.
    DeleteOnExit temporary;
    auto destination = options.keepWavAt;
    if (destination == juce::File{})
    {
        const auto folder = options.scratchFolder != juce::File{} ? options.scratchFolder : vibe::temporaryDirectory();
        destination = folder.getChildFile ("vibe-analysis-" + juce::Uuid().toString() + ".wav");
        temporary.file = destination;
    }

    RenderOptions renderOptions;
    renderOptions.sampleRate = options.sampleRate;
    renderOptions.blockSize = options.blockSize;
    renderOptions.bitDepth = 32;
    renderOptions.useMasterPlugins = useMasterPlugins;

    const auto rendered = renderToWav (edit, range, destination, renderOptions);
    if (rendered.pendingStretch)
    {
        auto result = failure (AnalysisRenderError::stretching, rendered.error);
        result.pendingStretch = rendered.pendingStretch;
        return result;
    }
    if (!rendered.ok)
        return failure (AnalysisRenderError::renderFailed, rendered.error);

    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    const std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (destination));
    if (reader == nullptr || reader->numChannels != 2 || reader->lengthInSamples > std::numeric_limits<int>::max())
        return failure (AnalysisRenderError::renderFailed, "Cannot read the rendered audio back");

    AnalysisRenderResult result;
    result.audio.setSize (2, static_cast<int> (reader->lengthInSamples));
    if (!reader->read (&result.audio, 0, result.audio.getNumSamples(), 0, true, true))
        return failure (AnalysisRenderError::renderFailed, "Cannot read the rendered audio back");
    result.sampleRate = reader->sampleRate;
    if (temporary.file == juce::File{})
        result.wavFile = destination;
    return result;
}

AnalysisWindow analysisWindow (model::Project& project, double startBeat, double endBeat, double sampleRate)
{
    const auto& tempo = project.edit().tempoSequence;
    const auto toSeconds = [&tempo] (double beats)
    { return tempo.toTime (tracktion::BeatPosition::fromBeats (beats)).inSeconds(); };
    const auto toBeats = [&tempo] (double seconds)
    { return tempo.toBeats (tracktion::TimePosition::fromSeconds (seconds)).inBeats(); };

    const auto startSeconds = toSeconds (startBeat);
    const auto endSeconds = toSeconds (endBeat);

    AnalysisWindow window;
    const auto contextStart = startSeconds - analysisContextBeforeSeconds;
    window.renderStartBeat = contextStart > 0.0 ? std::clamp (toBeats (contextStart), 0.0, startBeat) : 0.0;
    window.renderEndBeat = std::max (endBeat, toBeats (endSeconds + analysisContextAfterSeconds));

    // renderForAnalysis() renders round((end - start) seconds * sampleRate) samples from renderStartBeat.
    const auto renderStartSeconds = toSeconds (window.renderStartBeat);
    const auto renderLength = std::llround ((toSeconds (window.renderEndBeat) - renderStartSeconds) * sampleRate);
    window.length = std::llround ((endSeconds - startSeconds) * sampleRate);
    window.offset = std::clamp<std::int64_t> (std::llround ((startSeconds - renderStartSeconds) * sampleRate), 0,
                                              std::max<std::int64_t> (0, renderLength - window.length));
    window.length = std::min<std::int64_t> (window.length, renderLength - window.offset);
    return window;
}
} // namespace vibe::analysis
