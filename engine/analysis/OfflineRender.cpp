#include "vibe/analysis/OfflineRender.h"

#include "vibe/model/ClipWarp.h"
#include "vibe/model/Project.h"
#include "vibe/model/Sampler.h"

#include <atomic>
#include <memory>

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

/** Runs a render task as tracktion::EditRenderer does, but on a juce::Thread: the task's calls to the message thread
    (set-up and tear-down) then give up when the thread is told to exit. EditRenderer's thread waits for them forever
   once the message loop has quit, also in its destructor. */
class RenderThread final : public juce::Thread
{
public:
    explicit RenderThread (std::unique_ptr<tracktion::Renderer::RenderTask> taskToRun)
        : juce::Thread ("Vibe offline render")
        , task (std::move (taskToRun))
    {
    }

    ~RenderThread() override { stopThread (-1); }

    void run() override
    {
        while (!threadShouldExit() && task->runJob() == juce::ThreadPoolJob::jobNeedsRunningAgain)
        {
        }
        error = task->errorMessage;
        task.reset(); // may need the message thread, which waits for `finished`
        finished.store (true, std::memory_order_release);
    }

    [[nodiscard]] bool isFinished() const noexcept { return finished.load (std::memory_order_acquire); }
    /** Valid once finished. */
    [[nodiscard]] const juce::String& errorMessage() const noexcept { return error; }

private:
    std::unique_ptr<tracktion::Renderer::RenderTask> task;
    juce::String error;
    std::atomic<bool> finished{false};
};
} // namespace

RenderResult renderToWav (tracktion::Edit& edit, tracktion::TimeRange range, const juce::File& destination,
                          const RenderOptions& options)
{
    JUCE_ASSERT_MESSAGE_THREAD

    if (range.getLength() <= tracktion::TimeDuration())
        return failure ("Render range is empty");

    if (options.sampleRate < 8000.0 || options.sampleRate > 384000.0)
        return failure ("Unsupported sample rate: " + std::to_string (options.sampleRate));

    if (options.bitDepth != 16 && options.bitDepth != 24 && options.bitDepth != 32)
        return failure ("Unsupported bit depth: " + std::to_string (options.bitDepth) + " (use 16, 24 or 32)");

    if (options.blockSize < 16 || options.blockSize > 8192)
        return failure ("Unsupported block size: " + std::to_string (options.blockSize));

    if (destination == juce::File() || destination.isDirectory())
        return failure ("Invalid destination file: " + destination.getFullPathName().toStdString());

    if (const auto created = destination.getParentDirectory().createDirectory(); created.failed())
        return failure ("Cannot create folder " + destination.getParentDirectory().getFullPathName().toStdString() +
                        ": " + created.getErrorMessage().toStdString());

    if (destination.existsAsFile() && !destination.deleteFile())
        return failure ("Cannot overwrite " + destination.getFullPathName().toStdString());

    // T-132: warped clips play stretched copies of their files; a render uses the finished ones, never a stand-in.
    const model::WarpedAudioHold warpedAudio (edit);
    if (!warpedAudio.error().empty())
    {
        auto result = failure ("Cannot make the audio of a warped or pitched clip: " + warpedAudio.error());
        result.pendingStretch = warpedAudio.pending();
        return result;
    }

    // Rendering builds its own graph; it must not run while the Edit is attached to a device. The freed
    // playback context also tells a PlaybackController of this Edit that the stop is deliberate (it does not
    // restart playback); project Edits use the overload below, which suspends the controller explicitly.
    auto& transport = edit.getTransport();
    transport.stop (false, true);
    transport.freePlaybackContext();
    deinitialiseAllPlugins (edit);
    // T-045: samplers load changed sounds asynchronously (e.g. after undo/redo); render the current ones.
    model::loadPendingSamplerSounds (edit);

    auto& engine = edit.engine;

    tracktion::Renderer::Parameters params (edit);
    params.destFile = destination;
    params.audioFormat = engine.getAudioFileFormatManager().getWavFormat();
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

    // The render graph is built in this call; the render then runs on a worker thread. That worker marshals the
    // render-context set-up back to the message thread (callBlocking from RenderTask::renderAudio), so the message loop
    // is pumped here (nested dispatch loop) until it has finished.
    juce::String errorMessage;
    {
        const tracktion::Edit::ScopedRenderStatus renderStatus (edit, false);
        std::atomic<float> progress{0.0f};
        auto task = tracktion::render_utils::createRenderTask (params, {}, &progress, nullptr);
        if (task == nullptr)
            return failure ("Render failed: cannot build the render graph");
        RenderThread thread (std::move (task));
        thread.startThread();
        while (!thread.isFinished())
            if (!juce::MessageManager::getInstance()->runDispatchLoopUntil (5))
            {
                thread.stopThread (-1); // returns after the current block
                errorMessage = "the engine is shutting down";
                break;
            }
        if (errorMessage.isEmpty())
            errorMessage = thread.errorMessage();
    }

    deinitialiseAllPlugins (edit);

    if (errorMessage.isNotEmpty())
    {
        destination.deleteFile();
        return failure ("Render failed: " + errorMessage.toStdString());
    }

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
