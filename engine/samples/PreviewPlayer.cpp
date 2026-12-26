#include "vibe/samples/PreviewPlayer.h"

#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <exception>
#include <mutex>
#include <thread>
#include <utility>

namespace vibe::samples
{
namespace
{
using Clock = std::chrono::steady_clock;

/** Audio kept ready for the audio thread, and how much of it must be there before the preview sounds. */
constexpr double bufferSeconds = 1.0;
constexpr double prebufferSeconds = 0.15;
/** How often the thread of a preview looks for free space in its buffer. */
constexpr std::chrono::milliseconds refillInterval{50};
constexpr std::chrono::milliseconds slotRetryInterval{3};
/** Files that hang while they are opened, before start() refuses more. */
constexpr std::size_t maxPreviews = 16;
constexpr std::size_t maxEndedKept = 64;
constexpr int blockFrames = 4096;
} // namespace

struct PreviewPlayer::Preview
{
    std::int64_t id = 0;
    juce::File file;
    Owner owner = 0;
    double volumeDb = 0.0;                      ///< message thread
    bool announced = false;                     ///< message thread: start() returned it
    bool starting = true;                       ///< message thread: start() has not returned
    bool counted = false;                       ///< message thread: is in endedPreviews
    std::optional<EndReason> stopReason;        ///< message thread: why it was asked to stop
    std::thread thread;                         ///< message thread
    std::unique_ptr<audio::PreviewVoice> voice; ///< made before the thread starts
    std::atomic<bool> readFailed{false};
    std::atomic<double> lengthSeconds{0.0};

    std::mutex mutex;
    std::condition_variable changed; ///< opened, exited, or the voice was asked to stop
    std::optional<ReadFailure> openFailure;
    bool opened = false; ///< or failed to
    bool exited = false; ///< the thread needs nothing any more

    [[nodiscard]] bool hasEnded() const noexcept { return voice->ended() != audio::PreviewVoice::End::none; }

    /** Waits for `time`, or until somebody stops the voice. */
    void sleep (std::chrono::milliseconds time)
    {
        std::unique_lock lock (mutex);
        changed.wait_for (lock, time, [this] { return voice->isStopRequested(); });
    }
};

PreviewPlayer::PreviewPlayer (tracktion::Engine& engineToUse)
    : engine (engineToUse)
{
}

PreviewPlayer::~PreviewPlayer()
{
    JUCE_ASSERT_MESSAGE_THREAD
    for (const auto& preview : previews)
        stop (*preview, EndReason::stopped);

    // Let the fade out sound; a device that has stopped calling does not hold up the end for long.
    for (int i = 0; i < 50 && !mixer->isEmpty(); ++i)
        std::this_thread::sleep_for (std::chrono::milliseconds (2));
    if (attached)
        engine.getDeviceManager().deviceManager.removeAudioCallback (mixer.get());
    mixer->audioDeviceStopped(); // ends what is left, and nothing can be added any more

    const auto deadline = Clock::now() + shutdownTimeout;
    for (const auto& preview : previews)
    {
        if (!preview->thread.joinable())
            continue;
        std::unique_lock lock (preview->mutex);
        const bool exited = preview->changed.wait_until (lock, deadline, [&] { return preview->exited; });
        lock.unlock();
        if (exited)
            preview->thread.join();
        else
            preview->thread.detach(); // hangs in a file system call
    }
}

void PreviewPlayer::run (const std::shared_ptr<Preview>& preview, const std::shared_ptr<audio::PreviewMixer>& mixer,
                         const Opener& open) noexcept
{
    try
    {
        play (*preview, *mixer, open);
    }
    catch (const std::exception& error)
    {
        preview->readFailed = true;
        preview->voice->stop();
        const std::lock_guard lock (preview->mutex);
        if (!preview->opened)
            preview->openFailure = ReadFailure{ReadFailure::Kind::ioError, error.what()};
        preview->opened = true;
    }
    while (mixer->holds (*preview->voice))
        std::this_thread::sleep_for (slotRetryInterval);
    preview->voice->setEnded (audio::PreviewVoice::End::stopped); // unless it has ended otherwise
    {
        const std::lock_guard lock (preview->mutex);
        preview->opened = true;
        preview->exited = true;
    }
    preview->changed.notify_all();
}

void PreviewPlayer::play (Preview& preview, audio::PreviewMixer& mixer, const Opener& open)
{
    auto& voice = *preview.voice;
    std::optional<StereoReader> reader;
    {
        auto file = open();
        std::optional<ReadFailure> failure;
        if (auto* const problem = std::get_if<ReadFailure> (&file))
        {
            failure = std::move (*problem);
        }
        else
        {
            auto source = std::move (std::get<std::unique_ptr<juce::AudioFormatReader>> (file));
            preview.lengthSeconds = static_cast<double> (source->lengthInSamples) / source->sampleRate;
            reader.emplace (std::move (source), voice.getSampleRate(), StereoReader::Resampling::continuous);
        }
        {
            const std::lock_guard lock (preview.mutex);
            preview.opened = true;
            preview.openFailure = std::move (failure);
        }
        preview.changed.notify_all();
        if (!reader)
            return;
    }

    std::vector<float> left (blockFrames);
    std::vector<float> right (blockFrames);
    const auto prebuffer = static_cast<std::int64_t> (prebufferSeconds * voice.getSampleRate());
    std::int64_t written = 0;
    bool added = false;
    while (!voice.isStopRequested() && voice.ended() == audio::PreviewVoice::End::none)
    {
        if (reader && voice.freeFrames() >= blockFrames)
        {
            const auto count = reader->read (left.data(), right.data(), blockFrames);
            for (auto* const samples : {&left, &right})
                std::replace_if (
                    samples->begin(), samples->end(), [] (float value) { return !std::isfinite (value); }, 0.0f);
            voice.write (left.data(), right.data(), count);
            written += count;
            if (count < blockFrames)
            {
                preview.readFailed = reader->failed();
                reader.reset(); // closes the file
                voice.setEndOfFile();
            }
        }
        const bool full = !reader || voice.freeFrames() < blockFrames;
        if (!added && (full || written >= prebuffer))
        {
            const auto result = mixer.add (voice);
            if (result == audio::PreviewMixer::AddResult::noDevice)
            {
                voice.setEnded (audio::PreviewVoice::End::deviceChanged);
                return;
            }
            added = result == audio::PreviewMixer::AddResult::added;
            if (!added)
                preview.sleep (slotRetryInterval);
        }
        else if (full)
        {
            preview.sleep (refillInterval);
        }
    }
}

std::variant<PreviewPlayer::Status, PreviewPlayer::StartProblem, ReadFailure>
PreviewPlayer::start (const juce::File& file, Owner owner, double volumeDb, Opener open,
                      const std::function<bool()>& whileWaiting)
{
    JUCE_ASSERT_MESSAGE_THREAD
    update();
    if (!std::exchange (attached, true))
        engine.getDeviceManager().deviceManager.addAudioCallback (mixer.get());
    const auto sampleRate = mixer->deviceSampleRate();
    if (!(sampleRate > 0.0))
        return StartProblem::noDevice;
    if (previews.size() >= maxPreviews)
        return StartProblem::tooMany;

    const auto preview = std::make_shared<Preview>();
    preview->id = ++lastId;
    preview->file = file;
    preview->owner = owner;
    preview->volumeDb = volumeDb;
    preview->voice = std::make_unique<audio::PreviewVoice> (
        sampleRate, static_cast<int> (bufferSeconds * sampleRate),
        juce::Decibels::decibelsToGain (static_cast<float> (volumeDb), -1000.0f));
    preview->thread =
        std::thread ([preview, output = mixer, openFile = std::move (open)] { run (preview, output, openFile); });
    previews.push_back (preview);
    const juce::ScopeGuard started{[&preview] { preview->starting = false; }};

    const auto deadline = Clock::now() + openTimeout;
    for (;;)
    {
        {
            std::unique_lock lock (preview->mutex);
            if (preview->changed.wait_for (lock, std::chrono::milliseconds (2), [&] { return preview->opened; }))
            {
                if (preview->openFailure)
                    return *preview->openFailure;
                break;
            }
        }
        const bool goOn = !whileWaiting || whileWaiting();
        if (preview->stopReason)
            return StartProblem::stopped; // and the preview before stays as it is
        if (goOn && Clock::now() < deadline)
            continue;
        stop (*preview, EndReason::stopped);
        return goOn ? StartProblem::tooSlow : StartProblem::givenUp;
    }

    for (const auto& other : previews)
        if (other != preview)
            stop (*other, EndReason::replaced);
    preview->announced = true;
    return statusOf (*preview);
}

void PreviewPlayer::stop (Preview& preview, EndReason reason)
{
    if (preview.stopReason || preview.hasEnded())
        return;
    preview.stopReason = reason;
    {
        const std::lock_guard lock (preview.mutex); // so that the thread does not miss the wake-up
        preview.voice->stop();
    }
    preview.changed.notify_all();
}

bool PreviewPlayer::stop (std::optional<std::int64_t> id)
{
    JUCE_ASSERT_MESSAGE_THREAD
    update();
    bool stopped = false;
    for (const auto& preview : previews)
        if ((preview->announced || preview->starting) && !preview->stopReason && !preview->hasEnded() &&
            (!id || *id == preview->id))
        {
            stop (*preview, EndReason::stopped);
            stopped = true;
        }
    return stopped;
}

void PreviewPlayer::stopOf (Owner owner)
{
    JUCE_ASSERT_MESSAGE_THREAD
    for (const auto& preview : previews)
        if (preview->owner == owner)
            stop (*preview, EndReason::stopped);
}

bool PreviewPlayer::setVolume (double volumeDb)
{
    const auto playing = current();
    if (!playing)
        return false;
    for (const auto& preview : previews)
        if (preview->id == playing->id)
        {
            preview->volumeDb = volumeDb;
            preview->voice->setGain (juce::Decibels::decibelsToGain (static_cast<float> (volumeDb), -1000.0f));
        }
    return true;
}

PreviewPlayer::Status PreviewPlayer::statusOf (const Preview& preview) const
{
    const auto length = preview.lengthSeconds.load();
    return {preview.id, preview.file,
            std::min (length, static_cast<double> (preview.voice->playedFrames()) / preview.voice->getSampleRate()),
            length, preview.volumeDb};
}

std::optional<PreviewPlayer::Status> PreviewPlayer::current()
{
    JUCE_ASSERT_MESSAGE_THREAD
    update();
    for (const auto& preview : previews)
        if (preview->announced && !preview->stopReason && !preview->hasEnded())
            return statusOf (*preview); // start() stops all others
    return std::nullopt;
}

std::vector<PreviewPlayer::Ended> PreviewPlayer::takeEnded()
{
    JUCE_ASSERT_MESSAGE_THREAD
    update();
    return std::exchange (endedPreviews, {});
}

void PreviewPlayer::update()
{
    using End = audio::PreviewVoice::End;
    for (auto it = previews.begin(); it != previews.end();)
    {
        auto& preview = **it;
        if (const auto end = preview.voice->ended(); end != End::none && preview.announced && !preview.counted)
        {
            preview.counted = true;
            const auto reason = preview.readFailed          ? EndReason::failed
                                : end == End::finished      ? EndReason::finished
                                : end == End::deviceChanged ? EndReason::deviceChanged
                                                            : preview.stopReason.value_or (EndReason::stopped);
            endedPreviews.push_back ({preview.id, reason});
            if (endedPreviews.size() > maxEndedKept) // nobody asks
                endedPreviews.erase (endedPreviews.begin());
        }
        bool exited = false;
        {
            const std::lock_guard lock (preview.mutex);
            exited = preview.exited;
        }
        if (!exited || preview.starting || (preview.announced && !preview.counted))
        {
            ++it;
            continue;
        }
        preview.thread.join(); // it only has to return
        it = previews.erase (it);
    }
}
} // namespace vibe::samples
