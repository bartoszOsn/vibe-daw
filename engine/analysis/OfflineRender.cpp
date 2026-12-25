#include "vibe/analysis/OfflineRender.h"

#include "vibe/EngineHost.h"
#include "vibe/model/ClipWarp.h"
#include "vibe/model/Project.h"
#include "vibe/model/Sampler.h"
#include "vibe/model/StretchedAudio.h"

#include <atomic>
#include <memory>
#include <optional>
#include <utility>

namespace vibe
{
namespace
{
RenderResult failure (std::string message)
{
    RenderResult result;
    result.error = std::move (message);
    return result;
}

void deinitialiseAllPlugins (tracktion::Edit& edit)
{
    for (auto* plugin : tracktion::getAllPlugins (edit, true))
        while (!plugin->baseClassNeedsInitialising())
            plugin->baseClassDeinitialise();
}

/** Why these arguments cannot be rendered; empty if they can. */
std::string argumentProblem (tracktion::TimeRange range, const juce::File& destination, const RenderOptions& options)
{
    if (range.getLength() <= tracktion::TimeDuration())
        return "Render range is empty";

    if (options.sampleRate < 8000.0 || options.sampleRate > 384000.0)
        return "Unsupported sample rate: " + std::to_string (options.sampleRate);

    if (options.bitDepth != 16 && options.bitDepth != 24 && options.bitDepth != 32)
        return "Unsupported bit depth: " + std::to_string (options.bitDepth) + " (use 16, 24 or 32)";

    if (options.blockSize < 16 || options.blockSize > 8192)
        return "Unsupported block size: " + std::to_string (options.blockSize);

    if (destination == juce::File() || destination.isDirectory())
        return "Invalid destination file: " + destination.getFullPathName().toStdString();
    return {};
}

RenderResult stretchFailure (const model::WarpedAudioHold& warpedAudio)
{
    auto result = failure ("Cannot make the audio of a warped or pitched clip: " + warpedAudio.error());
    result.pendingStretch = warpedAudio.pending();
    return result;
}
} // namespace

struct OfflineRender::Session
{
    std::unique_ptr<model::WarpedAudioHold> warpedAudio;
    std::unique_ptr<tracktion::Edit::ScopedRenderStatus> renderStatus;
    juce::File unfinished; ///< the file `task` writes, until it is complete
    std::atomic<float> progress{0.0f};
    std::unique_ptr<tracktion::Renderer::RenderTask> task;

    ~Session() { endTask(); }
    /** Message thread: the graph goes, and with it what the plug-ins hold for it. */
    void endTask()
    {
        task.reset(); // closes the file
        if (unfinished != juce::File())
            unfinished.deleteFile();
        unfinished = juce::File();
    }
};

OfflineRender::OfflineRender() = default;

OfflineRender::~OfflineRender()
{
    JUCE_ASSERT_MESSAGE_THREAD;
}

RenderResult OfflineRender::run (tracktion::Edit& edit, tracktion::TimeRange range, const juce::File& destination,
                                 const RenderOptions& options, const TaskControl& control)
{
    if (auto problem = argumentProblem (range, destination, options); !problem.empty())
        return failure (std::move (problem));

    if (const auto created = destination.getParentDirectory().createDirectory(); created.failed())
        return failure ("Cannot create folder " + destination.getParentDirectory().getFullPathName().toStdString() +
                        ": " + created.getErrorMessage().toStdString());

    if (destination.existsAsFile() && !destination.deleteFile())
        return failure ("Cannot overwrite " + destination.getFullPathName().toStdString());

    // When the engine quits, the message thread does not serve this thread any more: then ~OfflineRender does it.
    const juce::ScopeGuard cleanUp{[&]
                                   {
                                       control.cleanUpOnMessageThread (
                                           [&]
                                           {
                                               if (session != nullptr)
                                                   session->endTask();
                                               deinitialiseAllPlugins (edit);
                                               session.reset();
                                           });
                                   }};

    std::optional<RenderResult> notReady;
    control.onMessageThread (
        [&]
        {
            session = std::make_unique<Session>();
            {
                // T-132: warped clips play stretched copies of their files; a render uses the finished ones, never a
                // stand-in. The caller has waited for them.
                const model::StretchedAudioCache::ScopedNoWaiting noWaiting (stretchedAudioCache (edit.engine));
                session->warpedAudio = std::make_unique<model::WarpedAudioHold> (edit);
            }
            if (!session->warpedAudio->error().empty())
            {
                notReady = stretchFailure (*session->warpedAudio);
                return;
            }
            deinitialiseAllPlugins (edit);
            // T-045: samplers load changed sounds asynchronously (e.g. after undo/redo); render the current ones.
            model::loadPendingSamplerSounds (edit);
            session->renderStatus = std::make_unique<tracktion::Edit::ScopedRenderStatus> (edit, false);
        });
    if (notReady)
        return *notReady;

    tracktion::Renderer::Parameters params (edit);
    params.destFile = destination;
    params.audioFormat = edit.engine.getAudioFileFormatManager().getWavFormat();
    params.bitDepth = options.bitDepth;
    params.sampleRateForAudio = options.sampleRate;
    params.blockSizeForAudio = options.blockSize;
    params.time = range;
    params.usePlugins = true;
    params.useMasterPlugins = options.useMasterPlugins;
    params.realTimeRender = false;
    params.ditheringEnabled = false;
    params.checkNodesForAudio = false; // an empty Edit renders silence instead of failing
    params.canRenderInMono = false;    // always stereo master
    params.mustRenderInMono = false;

    // Building the graph and preparing it (in the first runJob()) are steps on the message thread.
    control.onMessageThread (
        [&] { session->task = tracktion::render_utils::createRenderTask (params, {}, &session->progress, nullptr); });
    if (session->task == nullptr)
        return failure ("Render failed: cannot build the render graph");

    session->unfinished = destination;
    while (session->task->runJob() == juce::ThreadPoolJob::jobNeedsRunningAgain)
        control.throwIfCancelled();
    control.throwIfCancelled(); // then that is the reason of an error
    if (const auto& problem = session->task->errorMessage; problem.isNotEmpty())
        return failure ("Render failed: " + problem.toStdString());
    session->unfinished = juce::File();
    control.onMessageThread ([&] { session->endTask(); });

    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    const std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (destination));

    if (reader == nullptr)
        return failure ("Render produced no readable file at " + destination.getFullPathName().toStdString());

    RenderResult result;
    result.ok = true;
    result.file = destination;
    result.numSamples = reader->lengthInSamples;
    result.sampleRate = reader->sampleRate;
    result.numChannels = static_cast<int> (reader->numChannels);
    return result;
}

RenderResult renderToWav (tracktion::Edit& edit, tracktion::TimeRange range, const juce::File& destination,
                          const RenderOptions& options)
{
    JUCE_ASSERT_MESSAGE_THREAD

    if (auto problem = argumentProblem (range, destination, options); !problem.empty())
        return failure (std::move (problem));

    const model::WarpedAudioHold warpedAudio (edit); // waits
    if (!warpedAudio.error().empty())
        return stretchFailure (warpedAudio);

    // Rendering builds its own graph; it must not run while the Edit is attached to a device. The freed
    // playback context also tells a PlaybackController of this Edit that the stop is deliberate (it does not
    // restart playback); project Edits use the overload below, which suspends the controller explicitly.
    auto& transport = edit.getTransport();
    transport.stop (false, true);
    transport.freePlaybackContext();

    OfflineRender render;
    RenderResult result;
    try
    {
        runWithMessageLoop ([&] (const TaskControl& control)
                            { result = render.run (edit, range, destination, options, control); });
    }
    catch (const TaskCancelled& cancelled)
    {
        deinitialiseAllPlugins (edit); // if the thread could not any more
        return failure (std::string ("Render failed: ") + cancelled.what());
    }
    return result;
}

RenderResult renderToWav (model::Project& project, tracktion::TimeRange range, const juce::File& destination,
                          const RenderOptions& options)
{
    JUCE_ASSERT_MESSAGE_THREAD

    auto result = [&]
    {
        const model::PlaybackController::ScopedSuspend suspendPlayback (project.playback());
        return renderToWav (project.edit(), range, destination, options);
    }();
    // T-071: the render detached the Edit from the device; monitored track inputs attach it again.
    project.inputs().apply();
    return result;
}
} // namespace vibe
