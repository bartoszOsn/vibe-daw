#include "vibe/audio/PreviewMixer.h"

#include <algorithm>

namespace vibe::audio
{
PreviewVoice::PreviewVoice (double sampleRate, int capacityFrames, float initialGain)
    : rate (sampleRate)
    , gainStep (static_cast<float> (1.0 / std::max (1.0, rampSeconds * sampleRate)))
    , fifo (capacityFrames + 1) // an AbstractFifo holds one less than its size
    , buffer (2, capacityFrames + 1)
    , gain (initialGain)
    , currentGain (initialGain)
{
    buffer.clear();
}

void PreviewVoice::write (const float* left, const float* right, int frames) noexcept
{
    const auto scope = fifo.write (frames);
    const auto copy = [&] (int start, int count, int offset)
    {
        if (count <= 0)
            return;
        buffer.copyFrom (0, start, left + offset, count);
        buffer.copyFrom (1, start, right + offset, count);
    };
    copy (scope.startIndex1, scope.blockSize1, 0);
    copy (scope.startIndex2, scope.blockSize2, scope.blockSize1);
}

void PreviewVoice::setEnded (End reason) noexcept
{
    auto expected = End::none;
    end.compare_exchange_strong (expected, reason, std::memory_order_acq_rel);
}

bool PreviewVoice::mixInto (float* const* outputs, int numOutputs, int frames) noexcept
{
    const bool stopping = isStopRequested();
    // Before the number of frames: what was written before the end of the file is then counted, too.
    const bool complete = endOfFile.load (std::memory_order_acquire);
    const auto available = fifo.getNumReady();
    const auto count = std::min (available, frames);
    const auto target = stopping ? 0.0f : gain.load (std::memory_order_relaxed);

    const auto* const left = buffer.getReadPointer (0);
    const auto* const right = buffer.getReadPointer (1);
    float* const outLeft = numOutputs > 0 ? outputs[0] : nullptr;
    float* const outRight = numOutputs > 1 ? outputs[1] : nullptr;

    int start1 = 0, size1 = 0, start2 = 0, size2 = 0;
    fifo.prepareToRead (count, start1, size1, start2, size2);
    const auto mix = [&] (int start, int size, int offset)
    {
        for (int i = 0; i < size; ++i)
        {
            currentGain += std::clamp (target - currentGain, -gainStep, gainStep);
            const auto l = left[start + i] * currentGain;
            const auto r = right[start + i] * currentGain;
            if (outRight != nullptr)
            {
                if (outLeft != nullptr)
                    outLeft[offset + i] += l;
                outRight[offset + i] += r;
            }
            else if (outLeft != nullptr)
            {
                outLeft[offset + i] += numOutputs == 1 ? 0.5f * (l + r) : l;
            }
        }
    };
    mix (start1, size1, 0);
    mix (start2, size2, size1);
    fifo.finishedRead (size1 + size2);
    played.fetch_add (count, std::memory_order_relaxed);

    if (stopping && (currentGain <= 0.0f || count == 0))
        setEnded (End::stopped);
    else if (complete && count == available)
        setEnded (End::finished);
    else
        return true;
    return false;
}

PreviewMixer::AddResult PreviewMixer::add (PreviewVoice& voice)
{
    const std::lock_guard lock (deviceMutex);
    if (!(sampleRate > 0.0) || !juce::exactlyEqual (sampleRate, voice.getSampleRate()))
        return AddResult::noDevice;
    for (auto& slot : slots)
    {
        PreviewVoice* expected = nullptr;
        if (slot.compare_exchange_strong (expected, &voice, std::memory_order_acq_rel))
            return AddResult::added;
    }
    return AddResult::full;
}

bool PreviewMixer::holds (const PreviewVoice& voice) const noexcept
{
    return std::any_of (slots.begin(), slots.end(),
                        [&voice] (const auto& slot) { return slot.load (std::memory_order_acquire) == &voice; });
}

bool PreviewMixer::isEmpty() const noexcept
{
    return std::all_of (slots.begin(), slots.end(),
                        [] (const auto& slot) { return slot.load (std::memory_order_acquire) == nullptr; });
}

double PreviewMixer::deviceSampleRate() const
{
    const std::lock_guard lock (deviceMutex);
    return sampleRate;
}

void PreviewMixer::audioDeviceIOCallbackWithContext (const float* const*, int, float* const* outputs, int numOutputs,
                                                     int numSamples, const juce::AudioIODeviceCallbackContext&)
{
    for (int channel = 0; channel < numOutputs; ++channel)
        if (outputs[channel] != nullptr)
            juce::FloatVectorOperations::clear (outputs[channel], numSamples);

    for (auto& slot : slots)
        if (auto* const voice = slot.load (std::memory_order_acquire);
            voice != nullptr && !voice->mixInto (outputs, numOutputs, numSamples))
            slot.store (nullptr, std::memory_order_release); // from here on its owner may delete it
}

void PreviewMixer::endAll() noexcept
{
    for (auto& slot : slots)
        if (auto* const voice = slot.load (std::memory_order_acquire); voice != nullptr)
        {
            voice->setEnded (PreviewVoice::End::deviceChanged);
            slot.store (nullptr, std::memory_order_release);
        }
}

void PreviewMixer::audioDeviceAboutToStart (juce::AudioIODevice* device)
{
    const std::lock_guard lock (deviceMutex);
    endAll(); // a driver may restart without stopping first
    sampleRate = device != nullptr ? device->getCurrentSampleRate() : 0.0;
}

void PreviewMixer::audioDeviceStopped()
{
    const std::lock_guard lock (deviceMutex);
    endAll();
    sampleRate = 0.0;
}
} // namespace vibe::audio
