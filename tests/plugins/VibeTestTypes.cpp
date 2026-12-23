// VibeTestTypes: test VST3 effect (T-126) that passes audio through and has one parameter of every kind the engine
// recognises, plus unclear ones. Used only by the test suite.

#include <juce_audio_processors/juce_audio_processors.h>

#include <memory>

namespace
{
juce::NormalisableRange<float> skewed (float low, float high, float centre)
{
    juce::NormalisableRange<float> range (low, high);
    range.setSkewForCentre (centre);
    return range;
}

juce::AudioProcessorValueTreeState::ParameterLayout createLayout()
{
    using Attributes = juce::AudioParameterFloatAttributes;
    juce::AudioProcessorValueTreeState::ParameterLayout layout;
    layout.add (std::make_unique<juce::AudioParameterChoice> (
        juce::ParameterID{"mode", 1}, "Mode", juce::StringArray{"Low-pass", "High-pass", "Band-pass"}, 1));
    layout.add (std::make_unique<juce::AudioParameterBool> (juce::ParameterID{"drive", 1}, "Drive", true));
    // Shown in two units ("440 Hz", "1.20 kHz"); JUCE's default text parser reads only the leading number, in Hz.
    layout.add (std::make_unique<juce::AudioParameterFloat> (
        juce::ParameterID{"cutoff", 1}, "Cutoff", skewed (20.0f, 20000.0f, 1000.0f), 1000.0f,
        Attributes().withLabel ("Hz").withStringFromValueFunction (
            [] (float value, int) {
                return value < 1000.0f ? juce::String (value, 0) + " Hz" : juce::String (value / 1000.0f, 2) + " kHz";
            })));
    // Hz, but a modulation rate.
    layout.add (std::make_unique<juce::AudioParameterFloat> (
        juce::ParameterID{"rate", 1}, "Rate", juce::NormalisableRange<float> (0.0f, 10.0f), 2.0f,
        Attributes().withLabel ("Hz").withStringFromValueFunction ([] (float value, int)
                                                                   { return juce::String (value, 1) + " Hz"; })));
    layout.add (std::make_unique<juce::AudioParameterFloat> (
        juce::ParameterID{"time", 1}, "Time", juce::NormalisableRange<float> (0.0f, 2000.0f), 500.0f,
        Attributes().withLabel ("ms").withStringFromValueFunction ([] (float value, int)
                                                                   { return juce::String (value, 0) + " ms"; })));
    // Unclear: steps with the same text, and a frequency range without any unit.
    layout.add (std::make_unique<juce::AudioParameterChoice> (juce::ParameterID{"slot", 1}, "Slot",
                                                              juce::StringArray{"Empty", "Empty", "Used"}, 0));
    layout.add (std::make_unique<juce::AudioParameterFloat> (
        juce::ParameterID{"tone", 1}, "Tone", juce::NormalisableRange<float> (20.0f, 20000.0f), 1000.0f,
        Attributes().withStringFromValueFunction ([] (float value, int) { return juce::String (value, 0); })));
    return layout;
}

class VibeTestTypesProcessor final : public juce::AudioProcessor
{
public:
    VibeTestTypesProcessor()
        : AudioProcessor (BusesProperties()
                              .withInput ("Input", juce::AudioChannelSet::stereo(), true)
                              .withOutput ("Output", juce::AudioChannelSet::stereo(), true))
        , state (*this, nullptr, "VibeTestTypes", createLayout())
    {
    }

    const juce::String getName() const override { return "VibeTestTypes"; }

    void prepareToPlay (double, int) override {}
    void releaseResources() override {}

    using AudioProcessor::processBlock;
    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override {}

    double getTailLengthSeconds() const override { return 0.0; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }

    bool hasEditor() const override { return false; }
    juce::AudioProcessorEditor* createEditor() override { return nullptr; }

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
    juce::AudioProcessorValueTreeState state;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (VibeTestTypesProcessor)
};
} // namespace

// Called by JUCE's plugin wrapper; the wrapper takes ownership of the returned processor.
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return std::make_unique<VibeTestTypesProcessor>().release();
}
