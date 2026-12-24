// VibeTestOutputs: test VST3 instrument with five output buses (T-137): every C plays on bus 0 ("Kick"), every D on bus
// 1 ("Snare"), every E on bus 3 ("Rim", mono), every F on bus 4 ("Ride", off by default), all other notes on bus 2
// ("Hats"). The buses are stereo except "Rim". A note is a pure sine at its equal-tempered frequency
// (A4 = 440 Hz), amplitude 0.5 * velocity / 127, starting at phase 0 and ending at note-off without a release.
// Used only by the test suite.

#include <juce_audio_processors/juce_audio_processors.h>

#include <array>
#include <cmath>
#include <memory>

namespace
{
class VibeTestOutputsProcessor final : public juce::AudioProcessor
{
public:
    VibeTestOutputsProcessor()
        : AudioProcessor (BusesProperties()
                              .withOutput ("Kick", juce::AudioChannelSet::stereo(), true)
                              .withOutput ("Snare", juce::AudioChannelSet::stereo(), true)
                              .withOutput ("Hats", juce::AudioChannelSet::stereo(), true)
                              .withOutput ("Rim", juce::AudioChannelSet::mono(), true)
                              .withOutput ("Ride", juce::AudioChannelSet::stereo(), false))
    {
    }

    const juce::String getName() const override { return "VibeTestOutputs"; }

    bool isBusesLayoutSupported (const BusesLayout& layouts) const override
    {
        return layouts.getMainInputChannelSet().isDisabled() &&
               layouts.getMainOutputChannelSet() == juce::AudioChannelSet::stereo();
    }

    void prepareToPlay (double newSampleRate, int) override
    {
        sampleRate = newSampleRate;
        voices = {};
    }

    void releaseResources() override {}

    using AudioProcessor::processBlock;
    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override
    {
        buffer.clear();
        int position = 0;
        for (const auto metadata : midi)
        {
            const auto eventPosition = juce::jlimit (position, buffer.getNumSamples(), metadata.samplePosition);
            render (buffer, position, eventPosition);
            position = eventPosition;
            handle (metadata.getMessage());
        }
        render (buffer, position, buffer.getNumSamples());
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
    struct Voice
    {
        bool playing = false;
        double phase = 0.0; // radians
        float amplitude = 0.0f;
    };

    void handle (const juce::MidiMessage& message)
    {
        if (message.isNoteOn())
            voices[static_cast<std::size_t> (message.getNoteNumber())] = {true, 0.0, 0.5f * message.getFloatVelocity()};
        else if (message.isNoteOff())
            voices[static_cast<std::size_t> (message.getNoteNumber())].playing = false;
        else if (message.isAllNotesOff() || message.isAllSoundOff())
            voices = {};
    }

    void render (juce::AudioBuffer<float>& buffer, int start, int end)
    {
        for (std::size_t note = 0; note < voices.size(); ++note)
        {
            auto& voice = voices[note];
            if (!voice.playing)
                continue;
            const auto pitchClass = note % 12;
            const auto bus = pitchClass == 0 ? 0 : pitchClass == 2 ? 1 : pitchClass == 4 ? 3 : pitchClass == 5 ? 4 : 2;
            const auto increment = juce::MathConstants<double>::twoPi * 440.0 *
                                   std::pow (2.0, (static_cast<double> (note) - 69.0) / 12.0) / sampleRate;
            auto output = getBusBuffer (buffer, false, bus); // no channels while the host has the bus switched off
            for (int i = start; i < end; ++i)
            {
                const auto sample = voice.amplitude * static_cast<float> (std::sin (voice.phase));
                for (int ch = 0; ch < output.getNumChannels(); ++ch)
                    output.addSample (ch, i, sample);
                voice.phase = std::fmod (voice.phase + increment, juce::MathConstants<double>::twoPi);
            }
        }
    }

    std::array<Voice, 128> voices{};
    double sampleRate = 44100.0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (VibeTestOutputsProcessor)
};
} // namespace

// Called by JUCE's plugin wrapper; the wrapper takes ownership of the returned processor.
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return std::make_unique<VibeTestOutputsProcessor>().release();
}
