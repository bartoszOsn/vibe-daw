#pragma once

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_audio_devices/juce_audio_devices.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>

namespace vibe::audio
{
/**
    T-149: the sound of one sample preview on its way to the audio thread: a lock-free buffer that a reader thread fills
    (write(), setEndOfFile()) and the PreviewMixer empties. The volume and a stop are ramps, so neither clicks; the
   start is not, so that the attack of a drum stays as it is.
*/
class PreviewVoice final
{
public:
    enum class End
    {
        none,
        finished,     ///< played to the end of the file
        stopped,      ///< faded out after stop()
        deviceChanged ///< the audio device stopped or restarted
    };

    /** Length of a ramp over a gain of 1. */
    static constexpr double rampSeconds = 0.005;

    /** `sampleRate`: that of the audio device, at which the samples come. Allocates. */
    PreviewVoice (double sampleRate, int capacityFrames, float initialGain);
    PreviewVoice (const PreviewVoice&) = delete;
    PreviewVoice& operator= (const PreviewVoice&) = delete;

    // Reader thread.
    [[nodiscard]] int freeFrames() const noexcept { return fifo.getFreeSpace(); }
    /** Adds up to freeFrames() frames. */
    void write (const float* left, const float* right, int frames) noexcept;
    void setEndOfFile() noexcept { endOfFile.store (true, std::memory_order_release); }

    // Any thread.
    void setGain (float newGain) noexcept { gain.store (newGain, std::memory_order_relaxed); }
    void stop() noexcept { stopRequested.store (true, std::memory_order_release); }
    [[nodiscard]] bool isStopRequested() const noexcept { return stopRequested.load (std::memory_order_acquire); }
    [[nodiscard]] double getSampleRate() const noexcept { return rate; }
    /** Frames given to the audio device so far. */
    [[nodiscard]] std::int64_t playedFrames() const noexcept { return played.load (std::memory_order_relaxed); }
    [[nodiscard]] End ended() const noexcept { return end.load (std::memory_order_acquire); }
    /** Only the first end counts. */
    void setEnded (End reason) noexcept;

    /** Audio thread: adds the next frames to `outputs`. False once the voice has ended. */
    bool mixInto (float* const* outputs, int numOutputs, int frames) noexcept;

private:
    const double rate;
    const float gainStep;
    juce::AbstractFifo fifo;
    juce::AudioBuffer<float> buffer;
    std::atomic<float> gain;
    std::atomic<bool> stopRequested{false};
    std::atomic<bool> endOfFile{false};
    std::atomic<std::int64_t> played{0};
    std::atomic<End> end{End::none};
    float currentGain; ///< audio thread only
};

/**
    T-149: plays PreviewVoices at the audio output. A callback of its own beside Tracktion's in the
    juce::AudioDeviceManager, which adds their outputs: so a preview sounds whether the transport runs or not, and is
   not part of any project graph (renders, recordings, meters, live data).

    The audio thread neither allocates nor locks here: it reads the slots, which are atomic pointers. A voice belongs to
    its owner, who must keep it until holds() is false.
*/
class PreviewMixer final : public juce::AudioIODeviceCallback
{
public:
    enum class AddResult
    {
        added,
        full,    ///< too many voices still fade out: try again soon
        noDevice ///< no device runs, or none with the voice's sample rate
    };

    /** Not on the audio thread. */
    [[nodiscard]] AddResult add (PreviewVoice& voice);
    /** Whether the audio thread may still use the voice. Any thread. */
    [[nodiscard]] bool holds (const PreviewVoice& voice) const noexcept;
    [[nodiscard]] bool isEmpty() const noexcept;
    /** 0 if no device runs. Not on the audio thread. */
    [[nodiscard]] double deviceSampleRate() const;

    void audioDeviceIOCallbackWithContext (const float* const* inputs, int numInputs, float* const* outputs,
                                           int numOutputs, int numSamples,
                                           const juce::AudioIODeviceCallbackContext& context) override;
    void audioDeviceAboutToStart (juce::AudioIODevice* device) override;
    void audioDeviceStopped() override;

private:
    /** While the audio callback cannot run. */
    void endAll() noexcept;

    static_assert (std::atomic<PreviewVoice*>::is_always_lock_free);
    static_assert (std::atomic<PreviewVoice::End>::is_always_lock_free);
    static_assert (std::atomic<float>::is_always_lock_free);

    std::array<std::atomic<PreviewVoice*>, 8> slots{};
    mutable std::mutex deviceMutex; ///< never taken by the audio thread; guards sampleRate and adding
    double sampleRate = 0.0;
};
} // namespace vibe::audio
