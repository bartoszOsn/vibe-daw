#include "vibe/audio/LevelMeter.h"

#include <algorithm>
#include <cmath>

namespace vibe::audio
{
std::uint32_t LevelMeter::nowMilliseconds() noexcept
{
    return juce::Time::getMillisecondCounter();
}

void LevelMeter::process (const float* left, const float* right, int numSamples, double sampleRate) noexcept
{
    if (numSamples <= 0)
        return;

    const auto rate = sampleRate > 0.0 ? sampleRate : 48000.0;
    const auto blockSeconds = static_cast<double> (numSamples) / rate;
    const auto now = nowMilliseconds();

    // After a gap (nothing processed for a while), start from silence rather than from levels long gone.
    const bool fresh = !hasLevels.load (std::memory_order_relaxed) ||
                       now - lastUpdateMilliseconds.load (std::memory_order_relaxed) > staleAfterMilliseconds;

    const auto peakFall = static_cast<float> (std::pow (10.0, -peakFallDbPerSecond * blockSeconds / 20.0));
    const auto rmsKeep = static_cast<float> (std::exp (-blockSeconds / rmsTimeConstantSeconds));

    const std::array<const float*, 2> channels{left, right};
    for (std::size_t c = 0; c < channels.size(); ++c)
    {
        float blockPeak = 0.0f;
        double sumSquares = 0.0;
        if (const auto* samples = channels[c]; samples != nullptr)
        {
            for (int i = 0; i < numSamples; ++i)
            {
                const auto value = samples[i];
                blockPeak = std::max (blockPeak, std::abs (value));
                sumSquares += static_cast<double> (value) * static_cast<double> (value);
            }
        }
        const auto blockMeanSquare = static_cast<float> (sumSquares / static_cast<double> (numSamples));

        const auto oldPeak = fresh ? 0.0f : peak[c].load (std::memory_order_relaxed);
        const auto oldMeanSquare = fresh ? 0.0f : meanSquare[c].load (std::memory_order_relaxed);

        auto newPeak = std::max (blockPeak, oldPeak * peakFall);
        auto newMeanSquare = oldMeanSquare * rmsKeep + blockMeanSquare * (1.0f - rmsKeep);
        // NaN/Inf samples must not stick in the meter forever; tiny levels become exact silence (no denormals).
        if (!std::isfinite (newPeak) || newPeak < silenceThreshold)
            newPeak = 0.0f;
        if (!std::isfinite (newMeanSquare) || newMeanSquare < silenceThreshold * silenceThreshold)
            newMeanSquare = 0.0f;
        peak[c].store (newPeak, std::memory_order_relaxed);
        meanSquare[c].store (newMeanSquare, std::memory_order_relaxed);
    }

    lastUpdateMilliseconds.store (now, std::memory_order_relaxed);
    hasLevels.store (true, std::memory_order_release);
}

void LevelMeter::process (const juce::AudioBuffer<float>& buffer, int startSample, int numSamples,
                          double sampleRate) noexcept
{
    const auto numChannels = buffer.getNumChannels();
    if (numChannels <= 0 || numSamples <= 0)
    {
        process (nullptr, nullptr, numSamples, sampleRate);
        return;
    }

    const auto* left = buffer.getReadPointer (0, startSample);
    const auto* right = numChannels >= 2 ? buffer.getReadPointer (1, startSample) : left;
    process (left, right, numSamples, sampleRate);
}

LevelReading LevelMeter::read() const noexcept
{
    LevelReading reading;
    if (!hasLevels.load (std::memory_order_acquire) ||
        nowMilliseconds() - lastUpdateMilliseconds.load (std::memory_order_relaxed) > staleAfterMilliseconds)
        return reading;

    for (std::size_t c = 0; c < reading.peak.size(); ++c)
    {
        reading.peak[c] = peak[c].load (std::memory_order_relaxed);
        reading.rms[c] = std::sqrt (std::max (0.0f, meanSquare[c].load (std::memory_order_relaxed)));
    }
    return reading;
}

void LevelMeter::reset() noexcept
{
    hasLevels.store (false, std::memory_order_relaxed);
    for (std::size_t c = 0; c < peak.size(); ++c)
    {
        peak[c].store (0.0f, std::memory_order_relaxed);
        meanSquare[c].store (0.0f, std::memory_order_relaxed);
    }
}

float levelToMeterDb (float level) noexcept
{
    if (!(level > 0.0f) || !std::isfinite (level))
        return meterFloorDb;
    return std::max (meterFloorDb, 20.0f * std::log10 (level));
}

namespace
{
/** Passes its input through and feeds the audio to a LevelMeter (like tracktion::LevelMeasuringNode, without the
    LevelMeasurer's locks). */
class LevelMeterNode final : public tracktion::graph::Node
{
public:
    LevelMeterNode (std::unique_ptr<tracktion::graph::Node> inputNode, std::shared_ptr<LevelMeter> meterToUse)
        : input (std::move (inputNode))
        , meter (std::move (meterToUse))
    {
        setOptimisations ({tracktion::graph::ClearBuffers::no, tracktion::graph::AllocateAudioBuffer::no});
    }

    tracktion::graph::NodeProperties getNodeProperties() override
    {
        auto props = input->getNodeProperties();
        if (props.nodeID != 0)
            tracktion::hash_combine (props.nodeID, static_cast<std::size_t> (0x5649424d45544552ull)); // "VIBMETER"
        return props;
    }

    std::vector<tracktion::graph::Node*> getDirectInputNodes() override { return {input.get()}; }
    bool isReadyToProcess() override { return input->hasProcessed(); }

    void prepareToPlay (const tracktion::graph::PlaybackInitialisationInfo& info) override
    {
        sampleRate = info.sampleRate;
    }

    void process (ProcessContext& pc) override
    {
        auto source = input->getProcessedOutput();
        jassert (pc.buffers.audio.getSize() == source.audio.getSize());

        setAudioOutput (input.get(), source.audio);

        if (input->numOutputNodes == 1)
            pc.buffers.midi.swapWith (source.midi);
        else
            pc.buffers.midi.copyFrom (source.midi);

        const auto numChannels = source.audio.getNumChannels();
        const auto numFrames = static_cast<int> (source.audio.getNumFrames());
        if (numChannels == 0)
        {
            meter->process (nullptr, nullptr, numFrames, sampleRate);
            return;
        }

        const auto* left = source.audio.getChannel (0).data.data;
        const auto* right = numChannels >= 2 ? source.audio.getChannel (1).data.data : left;
        meter->process (left, right, numFrames, sampleRate);
    }

private:
    std::unique_ptr<tracktion::graph::Node> input;
    std::shared_ptr<LevelMeter> meter;
    double sampleRate = 48000.0;
};
} // namespace

std::unique_ptr<tracktion::graph::Node> makeLevelMeterNode (std::unique_ptr<tracktion::graph::Node> input,
                                                            std::shared_ptr<LevelMeter> meter)
{
    if (input == nullptr || meter == nullptr)
        return input;
    return std::make_unique<LevelMeterNode> (std::move (input), std::move (meter));
}
} // namespace vibe::audio
