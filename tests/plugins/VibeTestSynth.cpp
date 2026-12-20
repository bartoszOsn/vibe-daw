// VibeTestSynth: test VST3 instrument (T-038). Every note is a pure sine at the note's equal-tempered
// frequency (A4 = 440 Hz), amplitude = gain * velocity / 127, starting at phase 0 (no attack) and fading
// out linearly over 10 ms after note-off. Fully deterministic. One parameter (`gain`, 0..1) and two
// factory programs that set it: "Default" (0.5) and "Quiet" (0.125). Used only by the test suite.

#include <juce_audio_processors/juce_audio_processors.h>

#include <array>
#include <cmath>
#include <memory>

namespace
{
constexpr auto gainParameterId = "gain";

struct Program
{
    const char* name;
    float gain;
};

constexpr std::array<Program, 2> programs{{{"Default", 0.5f}, {"Quiet", 0.125f}}};

juce::AudioProcessorValueTreeState::ParameterLayout createLayout()
{
    juce::AudioProcessorValueTreeState::ParameterLayout layout;
    layout.add (std::make_unique<juce::AudioParameterFloat> (
        juce::ParameterID{gainParameterId, 1}, "Gain", juce::NormalisableRange<float> (0.0f, 1.0f), programs[0].gain));
    return layout;
}

class VibeTestSynthProcessor final : public juce::AudioProcessor
{
public:
    VibeTestSynthProcessor()
        : AudioProcessor (BusesProperties().withOutput ("Output", juce::AudioChannelSet::stereo(), true))
        , state (*this, nullptr, "VibeTestSynth", createLayout())
        , gain (state.getRawParameterValue (gainParameterId))
    {
    }

    const juce::String getName() const override { return "VibeTestSynth"; }

    bool isBusesLayoutSupported (const BusesLayout& layouts) const override
    {
        const auto& out = layouts.getMainOutputChannelSet();
        return layouts.getMainInputChannelSet().isDisabled() &&
               (out == juce::AudioChannelSet::mono() || out == juce::AudioChannelSet::stereo());
    }

    void prepareToPlay (double newSampleRate, int) override
    {
        sampleRate = newSampleRate;
        releaseSamples = juce::jmax (1, juce::roundToInt (0.010 * sampleRate));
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

    double getTailLengthSeconds() const override { return 0.010; }
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return false; }

    bool hasEditor() const override { return true; }
    juce::AudioProcessorEditor* createEditor() override
    {
        return std::make_unique<juce::GenericAudioProcessorEditor> (*this).release(); // the host owns the editor
    }

    int getNumPrograms() override { return static_cast<int> (programs.size()); }
    int getCurrentProgram() override { return currentProgram; }

    void setCurrentProgram (int index) override
    {
        if (index < 0 || index >= getNumPrograms())
            return;
        currentProgram = index;
        if (auto* parameter = state.getParameter (gainParameterId))
            parameter->setValueNotifyingHost (parameter->convertTo0to1 (programs[static_cast<size_t> (index)].gain));
    }

    const juce::String getProgramName (int index) override
    {
        return index >= 0 && index < getNumPrograms() ? programs[static_cast<size_t> (index)].name : "";
    }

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
    struct Voice
    {
        int note = -1;          // -1: free
        double phase = 0.0;     // radians
        double increment = 0.0; // radians per sample
        float velocity = 0.0f;  // 0..1
        int releaseLeft = -1;   // samples left in the release fade; -1 while the key is held
    };

    void handle (const juce::MidiMessage& message)
    {
        if (message.isNoteOn())
            startNote (message.getNoteNumber(), message.getFloatVelocity());
        else if (message.isNoteOff())
            stopNote (message.getNoteNumber());
        else if (message.isAllNotesOff() || message.isAllSoundOff())
            voices = {};
    }

    void startNote (int note, float velocity)
    {
        Voice* target = nullptr;
        for (auto& voice : voices)
            if (voice.note == note || (target == nullptr && voice.note < 0))
                target = &voice;
        if (target == nullptr)
            target = &voices[0]; // all voices busy: steal the first one

        const auto frequency = 440.0 * std::pow (2.0, (note - 69) / 12.0);
        *target = Voice{note, 0.0, juce::MathConstants<double>::twoPi * frequency / sampleRate, velocity, -1};
    }

    void stopNote (int note)
    {
        for (auto& voice : voices)
            if (voice.note == note && voice.releaseLeft < 0)
                voice.releaseLeft = releaseSamples;
    }

    void render (juce::AudioBuffer<float>& buffer, int start, int end)
    {
        const auto level = gain->load();
        for (auto& voice : voices)
        {
            for (int i = start; i < end && voice.note >= 0; ++i)
            {
                auto amplitude = level * voice.velocity;
                if (voice.releaseLeft >= 0)
                {
                    amplitude *= static_cast<float> (voice.releaseLeft) / static_cast<float> (releaseSamples);
                    if (--voice.releaseLeft < 0)
                        voice.note = -1;
                }
                const auto sample = amplitude * static_cast<float> (std::sin (voice.phase));
                for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
                    buffer.addSample (ch, i, sample);
                voice.phase = std::fmod (voice.phase + voice.increment, juce::MathConstants<double>::twoPi);
            }
        }
    }

    juce::AudioProcessorValueTreeState state;
    std::atomic<float>* gain;
    std::array<Voice, 16> voices{};
    double sampleRate = 44100.0;
    int releaseSamples = 441;
    int currentProgram = 0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (VibeTestSynthProcessor)
};
} // namespace

// Called by JUCE's plugin wrapper; the wrapper takes ownership of the returned processor.
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return std::make_unique<VibeTestSynthProcessor>().release();
}
