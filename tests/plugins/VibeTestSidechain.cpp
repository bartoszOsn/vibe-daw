// VibeTestSidechain: test VST3 effect (T-136) with a sidechain input bus, which is off by default as in many plugins.
// Output = main input + 0.5 * sidechain input, channel by channel, so a test can hear both. No parameters.

#include <juce_audio_processors/juce_audio_processors.h>

#include <memory>

namespace
{
class VibeTestSidechainProcessor final : public juce::AudioProcessor
{
public:
    VibeTestSidechainProcessor()
        : AudioProcessor (BusesProperties()
                              .withInput ("Input", juce::AudioChannelSet::stereo(), true)
                              .withInput ("Sidechain", juce::AudioChannelSet::stereo(), false)
                              .withOutput ("Output", juce::AudioChannelSet::stereo(), true))
    {
    }

    const juce::String getName() const override { return "VibeTestSidechain"; }

    bool isBusesLayoutSupported (const BusesLayout& layouts) const override
    {
        const auto& sidechain = layouts.getChannelSet (true, 1);
        return layouts.getMainInputChannelSet() == juce::AudioChannelSet::stereo() &&
               layouts.getMainOutputChannelSet() == juce::AudioChannelSet::stereo() &&
               (sidechain.isDisabled() || sidechain == juce::AudioChannelSet::stereo());
    }

    void prepareToPlay (double, int) override {}
    void releaseResources() override {}

    using AudioProcessor::processBlock;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override
    {
        for (int ch = 0; ch < 2; ++ch)
            if (ch + 2 < buffer.getNumChannels())
                buffer.addFrom (ch, 0, buffer, ch + 2, 0, buffer.getNumSamples(), 0.5f);
    }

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

    void getStateInformation (juce::MemoryBlock&) override {}
    void setStateInformation (const void*, int) override {}

private:
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (VibeTestSidechainProcessor)
};
} // namespace

// Called by JUCE's plugin wrapper; the wrapper takes ownership of the returned processor.
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return std::make_unique<VibeTestSidechainProcessor>().release();
}
