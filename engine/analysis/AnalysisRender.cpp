#include "vibe/analysis/AnalysisRender.h"

#include "vibe/Paths.h"
#include "vibe/analysis/OfflineRender.h"
#include "vibe/analysis/RenderCopy.h"
#include "vibe/audio/Sidechain.h"
#include "vibe/model/Devices.h"
#include "vibe/model/Layers.h"
#include "vibe/model/Master.h"
#include "vibe/model/Project.h"
#include "vibe/model/Sampler.h"
#include "vibe/model/Sends.h"
#include "vibe/model/Sidechain.h"
#include "vibe/model/Tracks.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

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
        addSourcesOf (track);
        for (auto* layer : model::allLayers (track)) // they stay in the track's state
            addSourcesOf (*layer);
        for (auto* inside : model::trackWithContents (track))
            if (inside != &track)
                add (*inside, asSource);
    }

    [[nodiscard]] const NeededTracks& result() const noexcept { return needed; }

private:
    void addSourcesOf (tracktion::Track& channel)
    {
        for (auto* plugin : channel.pluginList)
            if (auto* source = model::sidechainSourceOf (*plugin))
                add (*source, true);
    }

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
void writeCurrentPluginStates (tracktion::Edit& edit, juce::ValueTree& state, const std::function<void()>& betweenSteps)
{
    std::map<juce::String, juce::ValueTree> nodes;
    collectPluginNodes (state, nodes);
    for (auto* plugin : tracktion::getAllPlugins (edit, true))
        if (const auto node = nodes.find (plugin->itemID.toString()); node != nodes.end())
        {
            model::writeCurrentPluginState (*plugin, node->second);
            if (betweenSteps)
                betweenSteps();
        }
}

/** A copy of the project's state for a render: the project (tree, undo history, dirty flag, playback) is never touched.
    `keep`: only these tracks (keepOnlyTracks()); nullptr = everything. */
juce::ValueTree copyStateForRender (tracktion::Edit& edit, const std::set<juce::String>* keep,
                                    const std::function<void()>& betweenSteps)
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
    writeCurrentPluginStates (edit, state, betweenSteps);
    return state;
}

std::optional<std::set<juce::String>> toSet (const std::optional<std::vector<std::string>>& ids)
{
    if (!ids)
        return std::nullopt;
    std::set<juce::String> result;
    for (const auto& id : *ids)
        result.insert (juce::String (id));
    return result;
}

/** The ids of all tracks and groups below `parent`. */
void collectTrackIds (const juce::ValueTree& parent, std::set<juce::String>& ids)
{
    for (const auto child : parent)
        if (isTrackState (child))
        {
            ids.insert (child.getProperty (tracktion::IDs::id).toString());
            collectTrackIds (child, ids);
        }
}

/** A node taken out of the tree, to be put back later. */
struct TakenNode
{
    juce::ValueTree parent;
    int index = 0;
    juce::ValueTree node;
};

/** Hosted plugins below `parent`, in document order. */
void collectHostedPlugins (const juce::ValueTree& parent, std::vector<TakenNode>& found)
{
    for (int i = 0; i < parent.getNumChildren(); ++i)
        if (const auto child = parent.getChild (i);
            child.hasType (tracktion::IDs::PLUGIN) &&
            child.getProperty (tracktion::IDs::type).toString() == tracktion::ExternalPlugin::xmlTypeName)
            found.push_back ({parent, i, child});
        else
            collectHostedPlugins (child, found);
}

/** Loading one can take long, so each gets a step of its own. */
std::vector<TakenNode> takeHostedPlugins (const juce::ValueTree& parent)
{
    std::vector<TakenNode> taken;
    collectHostedPlugins (parent, taken);
    for (auto& plugin : taken)
        plugin.parent.removeChild (plugin.node, nullptr);
    return taken; // put back in this order, each index is right again
}

/** What Tracktion does at the end of loading an Edit, for the tracks and plugins that were added after that. */
void finishLoading (tracktion::Edit& edit)
{
    tracktion::TrackList::sortTracksByType (edit.state, nullptr);
    for (auto* track : tracktion::getAudioTracks (edit))
        track->getOutput().updateOutput();
    edit.updateMuteSoloStatuses();
    edit.dispatchPendingUpdatesSynchronously();
    for (auto* list : tracktion::getAllMacroParameterLists (edit))
        for (auto* macro : list->getMacroParameters())
            macro->initialise();
    for (auto* parameter : edit.getAllAutomatableParams (true))
        parameter->updateStream();
    model::loadPendingSamplerSounds (edit);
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

RenderCopy::RenderCopy (model::Project& project, const std::optional<std::vector<std::string>>& trackIds,
                        const std::function<void()>& betweenSteps)
    : engine (project.edit().engine)
    , state (
          [&]
          {
              const auto keep = toSet (trackIds);
              return copyStateForRender (project.edit(), keep ? &*keep : nullptr, betweenSteps);
          }())
    , stretched (project.edit(),
                 [&]
                 {
                     std::set<juce::String> ids; // not trackIds: a listed group is rendered with everything in it
                     collectTrackIds (state, ids);
                     return ids;
                 }())
    , audioFiles (project.keepAudioFiles())
    , editFile (project.edit().editFileRetriever)
{
    JUCE_ASSERT_MESSAGE_THREAD;
}

RenderCopy::~RenderCopy()
{
    JUCE_ASSERT_MESSAGE_THREAD;
}

std::unique_ptr<tracktion::Edit> RenderCopy::build (const StepRunner& runStep)
{
    std::vector<juce::ValueTree> tracks;
    std::vector<TakenNode> masterPlugins;
    std::unique_ptr<tracktion::Edit> built;
    try
    {
        runStep (
            [&]
            {
                for (int i = state.getNumChildren(); --i >= 0;)
                    if (isTrackState (state.getChild (i)))
                    {
                        tracks.insert (tracks.begin(), state.getChild (i));
                        state.removeChild (i, nullptr);
                    }
                masterPlugins = takeHostedPlugins (state);

                tracktion::Edit::Options options{engine, state, tracktion::ProjectItemID::createNewID (0)};
                options.role = tracktion::Edit::forRendering;
                // Relative audio paths resolve as in the project. Not with its resolver, which needs its Edit.
                options.editFileRetriever = editFile;
                options.numAudioTracks = 0;
                options.defaultMasterVolumedB = model::newProjectMasterVolumeDb; // only if the state has none
                built = tracktion::Edit::createEdit (std::move (options));
            });
        if (built == nullptr)
            return nullptr;

        const auto addPlugins = [&] (std::vector<TakenNode>& plugins)
        {
            for (auto& plugin : plugins)
                runStep ([&] { plugin.parent.addChild (plugin.node, plugin.index, nullptr); });
        };
        for (auto& track : tracks)
        {
            std::vector<TakenNode> plugins;
            runStep (
                [&]
                {
                    plugins = takeHostedPlugins (track);
                    built->state.appendChild (track, nullptr);
                    model::loadPendingSamplerSounds (*built);
                });
            addPlugins (plugins);
        }
        addPlugins (masterPlugins);
        runStep ([&] { finishLoading (*built); });
    }
    catch (...)
    {
        edit = std::move (built); // the message thread destroys it
        throw;
    }
    return built;
}

RenderResult RenderCopy::render (tracktion::TimeRange range, const juce::File& destination,
                                 const RenderOptions& options, const TaskControl& control,
                                 const std::function<void (tracktion::Edit&)>& prepare)
{
    const juce::ScopeGuard takeApart{[&] { control.cleanUpOnMessageThread ([this] { edit.reset(); }); }};
    edit = build ([&control] (const std::function<void()>& step) { control.onMessageThread (step); });
    if (edit == nullptr)
    {
        RenderResult result;
        result.error = "Cannot create the render copy of the project";
        return result;
    }
    if (prepare)
        control.onMessageThread ([&] { prepare (*edit); });
    return offlineRender.run (*edit, range, destination, options, control);
}

std::unique_ptr<tracktion::Edit> createTracksEdit (model::Project& project, const std::vector<std::string>& trackIds)
{
    JUCE_ASSERT_MESSAGE_THREAD
    return RenderCopy (project, trackIds).build ([] (const std::function<void()>& step) { step(); });
}

namespace
{
/** Why these settings cannot be rendered; nullopt if they can. */
std::optional<AnalysisRenderResult> settingsProblem (tracktion::TimeRange range, const AnalysisRenderOptions& options)
{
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
    return std::nullopt;
}

AnalysisRenderResult stretchFailure (const std::string& message, const std::optional<model::PendingStretch>& pending)
{
    auto result = failure (pending ? AnalysisRenderError::stretching : AnalysisRenderError::renderFailed, message);
    result.pendingStretch = pending;
    return result;
}

using RenderFunction = std::function<RenderResult (const juce::File& destination, const RenderOptions& options)>;

/** Renders into a WAV file with `render` and reads it back. On the task's thread. */
AnalysisRenderResult renderIntoMemory (const RenderFunction& render, const AnalysisRenderOptions& options,
                                       bool useMasterPlugins)
{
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

    const auto rendered = render (destination, renderOptions);
    if (!rendered.ok)
        return stretchFailure (rendered.error, rendered.pendingStretch);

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

/** Runs `work` on another thread and the message loop meanwhile. */
AnalysisRenderResult waitFor (const std::function<AnalysisRenderResult (const TaskControl&)>& work)
{
    AnalysisRenderResult result;
    try
    {
        runWithMessageLoop ([&] (const TaskControl& control) { result = work (control); });
    }
    catch (const TaskCancelled& cancelled)
    {
        return failure (AnalysisRenderError::renderFailed, cancelled.what());
    }
    return result;
}
} // namespace

AnalysisRender::AnalysisRender (model::Project& project, const AnalysisTarget& target, double startBeat, double endBeat,
                                const AnalysisRenderOptions& optionsToUse, const std::function<void()>& betweenSteps)
    : options (optionsToUse)
    , useMasterPlugins (target.kind == AnalysisTarget::Kind::master)
{
    JUCE_ASSERT_MESSAGE_THREAD
    refused = prepare (project, target, startBeat, endBeat, betweenSteps);
}

AnalysisRender::~AnalysisRender() = default;

std::optional<AnalysisRenderResult> AnalysisRender::prepare (model::Project& project, const AnalysisTarget& target,
                                                             double startBeat, double endBeat,
                                                             const std::function<void()>& betweenSteps)
{
    auto& edit = project.edit();

    // Target.
    std::optional<std::vector<std::string>> keep;
    if (target.kind == AnalysisTarget::Kind::tracks)
    {
        if (target.trackIds.empty())
            return failure (AnalysisRenderError::invalidTarget, "No tracks to render");
        for (const auto& id : target.trackIds)
        {
            auto* track = model::findTrack (edit, id);
            if (track == nullptr)
                return failure (AnalysisRenderError::invalidTarget, "Unknown track id: " + id);
        }
        keep = target.trackIds;
    }

    // Range (beats on the song timeline, converted with the project's tempo map).
    if (!std::isfinite (startBeat) || !std::isfinite (endBeat) || startBeat < 0.0 || endBeat <= startBeat)
        return failure (AnalysisRenderError::invalidRange, "Invalid beat range: need 0 <= start < end");

    const auto& tempo = edit.tempoSequence;
    range = {tempo.toTime (tracktion::BeatPosition::fromBeats (startBeat)),
             tempo.toTime (tracktion::BeatPosition::fromBeats (endBeat))};
    if (auto problem = settingsProblem (range, options))
        return problem;

    copy = std::make_unique<RenderCopy> (project, keep, betweenSteps);
    if (const auto& stretched = copy->warpedAudio(); !stretched.error().empty())
        return stretchFailure ("Cannot make the audio of a warped or pitched clip: " + stretched.error(),
                               stretched.pending());
    return std::nullopt;
}

AnalysisRenderResult AnalysisRender::run (const TaskControl& control)
{
    if (refused)
        return *refused;
    return renderIntoMemory ([&] (const juce::File& destination, const RenderOptions& renderOptions)
                             { return copy->render (range, destination, renderOptions, control); }, options,
                             useMasterPlugins);
}

AnalysisRenderResult renderForAnalysis (model::Project& project, const AnalysisTarget& target, double startBeat,
                                        double endBeat, const AnalysisRenderOptions& options)
{
    AnalysisRender render (project, target, startBeat, endBeat, options);
    if (render.problem())
        return *render.problem();
    return waitFor ([&] (const TaskControl& control) { return render.run (control); });
}

AnalysisRenderResult renderEditForAnalysis (OfflineRender& render, tracktion::Edit& edit, tracktion::TimeRange range,
                                            const AnalysisRenderOptions& options, bool useMasterPlugins,
                                            const TaskControl& control)
{
    if (auto problem = settingsProblem (range, options))
        return *problem;
    return renderIntoMemory ([&] (const juce::File& destination, const RenderOptions& renderOptions)
                             { return render.run (edit, range, destination, renderOptions, control); }, options,
                             useMasterPlugins);
}

AnalysisRenderResult renderEditForAnalysis (tracktion::Edit& edit, tracktion::TimeRange range,
                                            const AnalysisRenderOptions& options, bool useMasterPlugins)
{
    JUCE_ASSERT_MESSAGE_THREAD
    edit.getTransport().stop (false, true);
    edit.getTransport().freePlaybackContext();
    OfflineRender render;
    return waitFor ([&] (const TaskControl& control)
                    { return renderEditForAnalysis (render, edit, range, options, useMasterPlugins, control); });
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
