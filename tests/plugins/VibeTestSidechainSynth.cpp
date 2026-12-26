// VibeTestSidechainSynth: test VST3 instrument (T-138) with an audio input (unused) and a sidechain input bus, like a
// vocoder. Output = a sine of the last held note (amplitude 0.25 * velocity / 127) + 0.5 * sidechain input. No
// parameters.

#include <juce_audio_processors/juce_audio_processors.h>

#include <cmath>
#include <memory>

namespace
{
class VibeTestSidechainSynthProcessor final : public juce::AudioProcessor
{
public:
    VibeTestSidechainSynthProcessor()
        : AudioProcessor (BusesProperties()
                              .withInput ("Input", juce::AudioChannelSet::stereo(), true)
                              .withInput ("Sidechain", juce::AudioChannelSet::stereo(), false)
                              .withOutput ("Output", juce::AudioChannelSet::stereo(), true))
    {
    }

    const juce::String getName() const override { return "VibeTestSidechainSynth"; }

    bool isBusesLayoutSupported (const BusesLayout& layouts) const override
    {
        const auto& sidechain = layouts.getChannelSet (true, 1);
        return layouts.getMainInputChannelSet() == juce::AudioChannelSet::stereo() &&
               layouts.getMainOutputChannelSet() == juce::AudioChannelSet::stereo() &&
               (sidechain.isDisabled() || sidechain == juce::AudioChannelSet::stereo());
    }

    void prepareToPlay (double newSampleRate, int) override
    {
        sampleRate = newSampleRate;
        note = -1;
    }
    void releaseResources() override {}

    using AudioProcessor::processBlock;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override
    {
        const auto samples = buffer.getNumSamples();
        for (int ch = 0; ch < 2; ++ch)
        {
            buffer.clear (ch, 0, samples);
            if (ch + 2 < buffer.getNumChannels())
                buffer.addFrom (ch, 0, buffer, ch + 2, 0, samples, 0.5f);
        }
        int position = 0;
        for (const auto metadata : midi)
        {
            const auto end = juce::jlimit (position, samples, metadata.samplePosition);
            render (buffer, position, end);
            position = end;
            handle (metadata.getMessage());
        }
        render (buffer, position, samples);
    }

    double getTailLengthSeconds() const override { return 0.0; }
    bool acceptsMidi() const override { return true; }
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
    void handle (const juce::MidiMessage& message)
    {
        if (message.isNoteOn())
        {
            note = message.getNoteNumber();
            amplitude = 0.25f * message.getFloatVelocity();
            phase = 0.0;
        }
        else if ((message.isNoteOff() && message.getNoteNumber() == note) || message.isAllNotesOff() ||
                 message.isAllSoundOff())
            note = -1;
    }

    void render (juce::AudioBuffer<float>& buffer, int start, int end)
    {
        if (note < 0)
            return;
        const auto step =
            juce::MathConstants<double>::twoPi * juce::MidiMessage::getMidiNoteInHertz (note) / sampleRate;
        for (int i = start; i < end; ++i)
        {
            for (int ch = 0; ch < 2; ++ch)
                buffer.addSample (ch, i, amplitude * static_cast<float> (std::sin (phase)));
            phase = std::fmod (phase + step, juce::MathConstants<double>::twoPi);
        }
    }

    double sampleRate = 44100.0;
    double phase = 0.0;
    float amplitude = 0.0f;
    int note = -1; ///< -1: silent

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (VibeTestSidechainSynthProcessor)
};
} // namespace

// Called by JUCE's plugin wrapper; the wrapper takes ownership of the returned processor.
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return std::make_unique<VibeTestSidechainSynthProcessor>().release();
}
