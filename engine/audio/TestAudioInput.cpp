#include "vibe/audio/TestAudioInput.h"

#include <juce_audio_formats/juce_audio_formats.h>

#include <algorithm>

namespace vibe::audio
{
static_assert (std::atomic<std::uint64_t>::is_always_lock_free);
static_assert (std::atomic<std::int64_t>::is_always_lock_free);
static_assert (std::atomic<double>::is_always_lock_free);

//==============================================================================
std::optional<DeviceStreamClock::Snapshot> DeviceStreamClock::read() const noexcept
{
    for (;;)
    {
        const auto before = sequence.load (std::memory_order_acquire);
        if ((before & 1U) != 0)
            continue; // a publish is in progress (a few instructions on the audio thread)

        const Snapshot snapshot{startSample.load (std::memory_order_relaxed), wallMs.load (std::memory_order_relaxed),
                                rate.load (std::memory_order_relaxed), blockLength.load (std::memory_order_relaxed),
                                epochCount.load (std::memory_order_relaxed)};
        const bool valid = running.load (std::memory_order_relaxed) && published.load (std::memory_order_relaxed);
        std::atomic_thread_fence (std::memory_order_acquire);

        if (sequence.load (std::memory_order_relaxed) == before)
            return valid ? std::optional<Snapshot> (snapshot) : std::nullopt;
    }
}

DeviceStreamClock::State DeviceStreamClock::state() const noexcept
{
    for (;;)
    {
        const auto before = sequence.load (std::memory_order_acquire);
        if ((before & 1U) != 0)
            continue; // an update is in progress

        const State result{epochCount.load (std::memory_order_relaxed), running.load (std::memory_order_relaxed)};
        std::atomic_thread_fence (std::memory_order_acquire);

        if (sequence.load (std::memory_order_relaxed) == before)
            return result;
    }
}

void DeviceStreamClock::start (double sampleRate) noexcept
{
    const auto s = sequence.load (std::memory_order_relaxed);
    sequence.store (s + 1, std::memory_order_relaxed);
    std::atomic_thread_fence (std::memory_order_release);
    rate.store (sampleRate, std::memory_order_relaxed);
    startSample.store (0, std::memory_order_relaxed);
    blockLength.store (0, std::memory_order_relaxed);
    processed.store (-1, std::memory_order_relaxed);
    published.store (false, std::memory_order_relaxed);
    epochCount.store (epochCount.load (std::memory_order_relaxed) + 1, std::memory_order_relaxed);
    running.store (true, std::memory_order_relaxed);
    sequence.store (s + 2, std::memory_order_release);
}

void DeviceStreamClock::publish (std::int64_t blockStartSample, int numSamples, double blockWallMs) noexcept
{
    const auto s = sequence.load (std::memory_order_relaxed);
    sequence.store (s + 1, std::memory_order_relaxed);
    std::atomic_thread_fence (std::memory_order_release);
    startSample.store (blockStartSample, std::memory_order_relaxed);
    wallMs.store (blockWallMs, std::memory_order_relaxed);
    blockLength.store (numSamples, std::memory_order_relaxed);
    published.store (true, std::memory_order_relaxed);
    sequence.store (s + 2, std::memory_order_release);
}

void DeviceStreamClock::stop() noexcept
{
    const auto s = sequence.load (std::memory_order_relaxed);
    sequence.store (s + 1, std::memory_order_relaxed);
    std::atomic_thread_fence (std::memory_order_release);
    running.store (false, std::memory_order_relaxed);
    sequence.store (s + 2, std::memory_order_release);
}

//==============================================================================
std::shared_ptr<const TestAudioInput> TestAudioInput::load (const juce::File& file, std::string& error)
{
    error.clear();
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();

    const std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (file));
    if (reader == nullptr)
    {
        error = "cannot read the test audio input file '" + file.getFullPathName().toStdString() + "'";
        return nullptr;
    }

    const auto length = reader->lengthInSamples;
    if (length <= 0 || reader->numChannels == 0)
    {
        error = "the test audio input file '" + file.getFullPathName().toStdString() + "' has no samples";
        return nullptr;
    }
    if (length > maxLengthSamples)
    {
        error = "the test audio input file '" + file.getFullPathName().toStdString() + "' is longer than " +
                std::to_string (maxLengthSamples) + " samples";
        return nullptr;
    }

    std::shared_ptr<TestAudioInput> input (new TestAudioInput()); // private constructor
    input->sourceFile = file;
    input->numFileChannels = static_cast<int> (reader->numChannels);
    input->sampleRate = reader->sampleRate;

    const auto numSamples = static_cast<int> (length);
    input->samples.setSize (testInputChannels, numSamples);
    input->samples.clear();

    const auto channelsToRead = std::min (input->numFileChannels, testInputChannels);
    if (!reader->read (&input->samples, 0, numSamples, 0, true, channelsToRead > 1))
    {
        error = "cannot read the samples of '" + file.getFullPathName().toStdString() + "'";
        return nullptr;
    }

    if (channelsToRead == 1)
        input->samples.copyFrom (1, 0, input->samples, 0, 0, numSamples);

    return input;
}

std::shared_ptr<const TestAudioInput> TestAudioInput::silent()
{
    return std::shared_ptr<const TestAudioInput> (new TestAudioInput()); // private constructor
}

void TestAudioInput::read (std::int64_t streamSample, float* const* destination, int numChannels,
                           int numSamples) const noexcept
{
    const auto length = static_cast<std::int64_t> (samples.getNumSamples());

    for (int channel = 0; channel < numChannels; ++channel)
    {
        auto* dest = destination[channel];
        if (dest == nullptr)
            continue;

        if (length == 0 || channel >= samples.getNumChannels())
        {
            juce::FloatVectorOperations::clear (dest, numSamples);
            continue;
        }

        const auto* source = samples.getReadPointer (channel);
        auto position = streamSample % length;
        if (position < 0)
            position += length;

        int written = 0;
        while (written < numSamples)
        {
            const auto run = static_cast<int> (std::min<std::int64_t> (numSamples - written, length - position));
            juce::FloatVectorOperations::copy (dest + written, source + position, run);
            written += run;
            position = 0;
        }
    }
}
} // namespace vibe::audio
