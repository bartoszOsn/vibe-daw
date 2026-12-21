// VibeTestGain: test VST3 effect (T-038). Stereo (or mono) gain with one parameter, `gainDb`
// (-60..+12 dB, linear range, default 0 dB), and state save/restore. Used only by the test suite.

#include <juce_audio_processors/juce_audio_processors.h>

#include <cmath>
#include <memory>

namespace
{
constexpr auto gainParameterId = "gainDb";

juce::AudioProcessorValueTreeState::ParameterLayout createLayout()
{
    juce::AudioProcessorValueTreeState::ParameterLayout layout;
    layout.add (std::make_unique<juce::AudioParameterFloat> (
        juce::ParameterID{gainParameterId, 1}, "Gain", juce::NormalisableRange<float> (-60.0f, 12.0f), 0.0f,
        juce::AudioParameterFloatAttributes().withLabel ("dB").withStringFromValueFunction (
            [] (float value, int)
            {
                // Round to the displayed 0.1 dB first, so a value a hair below 0 (float rounding of the
                // normalised value, e.g. with fused multiply-add on arm64) reads "0.0 dB", not "-0.0 dB".
                const auto tenths = std::round (value * 10.0f) / 10.0f;
                return juce::String (std::abs (tenths) < 0.05f ? 0.0f : tenths, 1) + " dB";
            })));
    return layout;
}

class VibeTestGainProcessor final : public juce::AudioProcessor
{
public:
    VibeTestGainProcessor()
        : AudioProcessor (BusesProperties()
                              .withInput ("Input", juce::AudioChannelSet::stereo(), true)
                              .withOutput ("Output", juce::AudioChannelSet::stereo(), true))
        , state (*this, nullptr, "VibeTestGain", createLayout())
        , gainDb (state.getRawParameterValue (gainParameterId))
    {
    }

    const juce::String getName() const override { return "VibeTestGain"; }

    bool isBusesLayoutSupported (const BusesLayout& layouts) const override
    {
        const auto& out = layouts.getMainOutputChannelSet();
        return (out == juce::AudioChannelSet::mono() || out == juce::AudioChannelSet::stereo()) &&
               layouts.getMainInputChannelSet() == out;
    }

    void prepareToPlay (double, int) override { lastGain = currentGain(); }
    void releaseResources() override {}

    using AudioProcessor::processBlock;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override
    {
        // Ramp from the previous block's gain to avoid zipper noise; constant once the parameter settles.
        const auto target = currentGain();
        for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
            buffer.applyGainRamp (ch, 0, buffer.getNumSamples(), lastGain, target);
        lastGain = target;
    }

    double getTailLengthSeconds() const override { return 0.0; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }

    bool hasEditor() const override { return true; }
    juce::AudioProcessorEditor* createEditor() override
    {
        return std::make_unique<juce::GenericAudioProcessorEditor> (*this).release(); // the host owns the editor
    }

    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return "Default"; }
    void changeProgramName (int, const juce::String&) override {}

    void getStateInformation (juce::MemoryBlock& destData) override
    {
        if (const auto xml = state.copyState().createXml())
            copyXmlToBinary (*xml, destData);
    }

    void setStateInformation (const void* data, int sizeInBytes) override
    {
        if (const auto xml = getXmlFromBinary (data, sizeInBytes);
            xml != nullptr && xml->hasTagName (state.state.getType()))
            state.replaceState (juce::ValueTree::fromXml (*xml));
    }

private:
    [[nodiscard]] float currentGain() const noexcept
    {
        return juce::Decibels::decibelsToGain (gainDb->load(), -1000.0f);
    }

    juce::AudioProcessorValueTreeState state;
    std::atomic<float>* gainDb;
    float lastGain = 1.0f;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (VibeTestGainProcessor)
};
} // namespace

// Called by JUCE's plugin wrapper; the wrapper takes ownership of the returned processor.
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return std::make_unique<VibeTestGainProcessor>().release();
}
