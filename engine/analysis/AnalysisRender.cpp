#include "vibe/analysis/AnalysisRender.h"

#include "vibe/Paths.h"
#include "vibe/analysis/OfflineRender.h"
#include "vibe/model/Devices.h"
#include "vibe/model/Master.h"
#include "vibe/model/Project.h"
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

/** T-122: replaces the groups in a copied Edit state by the tracks in them, in display order. */
void dissolveGroups (juce::ValueTree& state)
{
    for (int i = 0; i < state.getNumChildren();)
    {
        auto group = state.getChild (i);
        if (!group.hasType (tracktion::IDs::FOLDERTRACK))
        {
            ++i;
            continue;
        }
        state.removeChild (i, nullptr);
        auto position = i; // stays at the group's first track, which may be a group itself
        for (int c = 0; c < group.getNumChildren();)
        {
            const auto child = group.getChild (c);
            if (!child.hasType (tracktion::IDs::TRACK) && !child.hasType (tracktion::IDs::FOLDERTRACK))
            {
                ++c;
                continue;
            }
            group.removeChild (c, nullptr);
            state.addChild (child, position++, nullptr);
        }
    }
}

/**
    Reduces a copied Edit state to the given tracks (EditItemIDs): every other arrangement track (incl. returns) is
    removed, the kept tracks lose their sends and their mute/solo flags, and the master plugins are dropped (the
    render leaves out the master chain anyway; this avoids instantiating them). A kept track of a group is rendered
    as it goes into the group (T-122).
*/
void keepOnlyTracks (juce::ValueTree& state, const std::set<juce::String>& keep)
{
    dissolveGroups (state);
    for (int i = state.getNumChildren(); --i >= 0;)
    {
        auto child = state.getChild (i);
        if (!child.hasType (tracktion::IDs::TRACK))
            continue;

        if (keep.count (child.getProperty (tracktion::IDs::id).toString()) == 0)
        {
            state.removeChild (i, nullptr);
            continue;
        }

        child.setProperty (tracktion::IDs::mute, false, nullptr);
        child.setProperty (tracktion::IDs::solo, false, nullptr);
        child.setProperty (tracktion::IDs::soloIsolate, false, nullptr);

        for (int p = child.getNumChildren(); --p >= 0;)
        {
            const auto plugin = child.getChild (p);
            if (plugin.hasType (tracktion::IDs::PLUGIN) &&
                plugin.getProperty (tracktion::IDs::type).toString() == tracktion::AuxSendPlugin::xmlTypeName)
                child.removeChild (p, nullptr);
        }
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
            if (model::isGroup (*track))
                return failure (AnalysisRenderError::invalidTarget, "Rendering a group is not supported yet: " + id);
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

    // A temporary Edit built from a copy of the project's state: the project (tree, undo history, dirty flag,
    // playback) is never touched.
    auto state = edit.state.createCopy();
    if (target.kind == AnalysisTarget::Kind::tracks)
        keepOnlyTracks (state, keep);
    writeCurrentPluginStates (edit, state);

    tracktion::Edit::Options editOptions{edit.engine, state, tracktion::ProjectItemID::createNewID (0)};
    editOptions.role = tracktion::Edit::forRendering;
    editOptions.editFileRetriever = edit.editFileRetriever; // relative audio paths resolve as in the project
    editOptions.filePathResolver = edit.filePathResolver;
    editOptions.numAudioTracks = 0;
    editOptions.defaultMasterVolumedB = model::newProjectMasterVolumeDb; // only if the state has none
    auto copy = tracktion::Edit::createEdit (std::move (editOptions));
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
