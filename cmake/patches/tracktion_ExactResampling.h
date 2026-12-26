// Vibe DAW patch (T-121), see cmake/Dependencies.cmake. Pasted into Tracktion's playback/graph/tracktion_WaveNode.cpp
// (hence no include guard or namespace) after the class LagrangeResamplerReader, which it replaces for clips without a
// Tracktion warp map; it is not #included anywhere.

/** Plays a file of any sample rate from its exact place in every block.

    LagrangeResamplerReader rounds the place in the file and the number of samples it reads to whole samples in each
    block, so every block is shifted and stretched a little differently: at 44.1 kHz on a 48 kHz device a 1 kHz sine had
    noise at -28 dB. Here each output sample is interpolated at position + i * ratio, with JUCE's Lagrange kernel, from
    file samples that are read for the block. No state goes from block to block except the position, so the result does
    not depend on the size of the blocks or on where playback started. If the rates are equal, the samples are copied.

    Audio thread safe like the class it replaces: the scratch buffer comes from the same pool. */
class ExactResamplerReader final : public ResamplerReader
{
public:
    ExactResamplerReader (std::unique_ptr<AudioReader> input, double sampleRateToConvertTo)
        : ResamplerReader (std::move (input)), destSampleRate (sampleRateToConvertTo)
    {
    }

    SampleCount getPosition() override
    {
        return toSamples (TimePosition::fromSeconds (position / sourceSampleRate), destSampleRate);
    }

    void setPosition (SampleCount t) override        { setPosition (TimePosition::fromSamples (t, destSampleRate)); }
    void setPosition (TimePosition t) override       { position = t.inSeconds() * sourceSampleRate; }
    void reset() override                            {}
    double getSampleRate() override                  { return destSampleRate; }
    void setSpeedRatio (double newSpeedRatio) override { assert (newSpeedRatio > 0); speedRatio = newSpeedRatio; }
    void setGains (float left, float right) override { gains[0] = left; gains[1] = right; }

    /** The whole sample that is nearest to a place in a file. A place exactly between two samples (every odd beat at
        96 BPM and 44.1 kHz) is always the earlier one, so a clip that starts there begins with the first sample of its
        file, as the repeats of a loop do (T-119). 10 ns are far more than the rounding error of the place. */
    static double nearestSample (double place, double sampleRate)
    {
        return std::ceil (place - 0.5 - 1.0e-8 * sampleRate);
    }

    /** The offset of a clip changed by up to half a sample of its file, so that the file's samples lie on whole
        samples of the song, counted at the file's rate, whatever the rate of the device. */
    static TimeDuration alignedOffset (TimeDuration offset, TimePosition clipStart, double fileSampleRate, double clipSpeedRatio)
    {
        if (clipSpeedRatio != 1.0 || ! (fileSampleRate > 0.0))
            return offset;

        const auto shift = (offset - toDuration (clipStart)).inSeconds() * fileSampleRate;
        return TimeDuration::fromSeconds (nearestSample (shift, fileSampleRate) / fileSampleRate) + toDuration (clipStart);
    }

    bool readSamples (choc::buffer::ChannelArrayView<float>& destBuffer) override
    {
        const auto numFrames = static_cast<int> (destBuffer.getNumFrames());
        const auto numChannels = destBuffer.getNumChannels();

        if (numFrames <= 0)
            return true;

        const auto ratio = sourceSampleRate / destSampleRate * speedRatio;

        if (std::abs (ratio - 1.0) < 1.0e-9)
        {
            const auto start = nearestSample (position, sourceSampleRate);
            position = start + numFrames;
            source->setPosition (static_cast<SampleCount> (start));
            const bool ok = source->readSamples (destBuffer);

            for (choc::buffer::ChannelCount channel = 0; channel < numChannels; ++channel)
                if (gains[channel & 1] != 1.0f)
                    juce::FloatVectorOperations::multiply (destBuffer.getChannel (channel).data.data, gains[channel & 1], numFrames);

            return ok;
        }

        constexpr int samplesBefore = 2, samplesAfter = 2; // of the kernel
        const auto first = std::floor (position);
        const auto start = position - first;
        const auto numToRead = static_cast<int> (start + (numFrames - 1) * ratio) + 1 + samplesBefore + samplesAfter;

        AudioScratchBuffer fileData (static_cast<int> (numChannels), numToRead);
        auto fileDataView = toBufferView (fileData.buffer).getStart (static_cast<choc::buffer::FrameCount> (numToRead));
        source->setPosition (static_cast<SampleCount> (first) - samplesBefore);
        const bool ok = source->readSamples (fileDataView); // silence where it fails (T-123)

        for (int i = 0; i < numFrames; ++i)
        {
            const auto place = start + i * ratio;
            const auto index = static_cast<int> (place);
            const auto x = static_cast<float> (place - index); // 0...1 behind the middle one of five samples
            const float a = x + 2.0f, b = x + 1.0f, c = x - 1.0f, d = x - 2.0f;
            const float weights[] = { b * x * c * d / 24.0f, -a * x * c * d / 6.0f, a * b * c * d / 4.0f,
                                      -a * b * x * d / 6.0f, a * b * x * c / 24.0f };

            for (choc::buffer::ChannelCount channel = 0; channel < numChannels; ++channel)
            {
                const auto* in = fileData.buffer.getReadPointer (static_cast<int> (channel), index);
                destBuffer.getSample (channel, static_cast<choc::buffer::FrameCount> (i))
                    = gains[channel & 1] * (in[0] * weights[0] + in[1] * weights[1] + in[2] * weights[2]
                                            + in[3] * weights[3] + in[4] * weights[4]);
            }
        }

        position += numFrames * ratio;
        return ok;
    }

    const double destSampleRate;
    const double sourceSampleRate { source->getSampleRate() };
    double speedRatio = 1.0, position = 0.0; // position: of the next output sample, in samples of the file
    float gains[2] = { 1.0f, 1.0f };
};
