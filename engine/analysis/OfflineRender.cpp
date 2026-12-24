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
        return failure ("Cannot stretch the audio of a warped clip: " + warpedAudio.error());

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

    // tracktion::EditRenderer::render builds the render graph synchronously in this call (its
    // callBlocking runs inline because we are already on the message thread) and then renders on a
    // worker thread. That worker marshals the render-context set-up back to the message thread
    // (callBlocking from RenderTask::renderAudio), so the message loop is pumped here (nested
    // dispatch loop) until the completion callback has fired.
    struct Completion
    {
        std::atomic<bool> finished{false};
        std::string error;
    };
    auto completion = std::make_shared<Completion>();

    {
        auto handle = tracktion::EditRenderer::render (params,
                                                       [completion] (tl::expected<juce::File, std::string> outcome)
                                                       {
                                                           if (!outcome)
                                                               completion->error = outcome.error();
                                                           completion->finished.store (true, std::memory_order_release);
                                                       });

        while (!completion->finished.load (std::memory_order_acquire))
            juce::MessageManager::getInstance()->runDispatchLoopUntil (5);

        handle.reset(); // joins the render thread
    }

    const juce::String errorMessage (completion->error);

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
