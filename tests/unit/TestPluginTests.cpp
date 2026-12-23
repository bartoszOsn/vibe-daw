// T-038: the test VST3 plugins in tests/plugins/, loaded with JUCE's VST3 hosting (juce::VST3PluginFormat) in
// this process. VibeTestCrash is deliberately never loaded here: it crashes its host process.

#include <juce_audio_processors/juce_audio_processors.h>

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <memory>
#include <vector>

namespace
{
constexpr double sampleRate = 48000.0;
constexpr int blockSize = 512;

juce::File testPluginsDir()
{
    return juce::File (juce::String::fromUTF8 (VIBE_TEST_PLUGINS_DIR));
}

/** Loads <VIBE_TEST_PLUGINS_DIR>/<name>.vst3 (stereo, prepared to play at 48 kHz / 512 samples). */
std::unique_ptr<juce::AudioPluginInstance> loadTestPlugin (const juce::String& name)
{
    const auto bundle = testPluginsDir().getChildFile (name + ".vst3");
    INFO ("bundle: " << bundle.getFullPathName());
    REQUIRE (bundle.exists());

    juce::VST3PluginFormat format;
    juce::OwnedArray<juce::PluginDescription> types;
    format.findAllTypesForFile (types, bundle.getFullPathName());
    REQUIRE (types.size() == 1);
    CHECK (types[0]->name == name);

    juce::String error;
    auto instance = format.createInstanceFromDescription (*types[0], sampleRate, blockSize, error);
    INFO ("error: " << error);
    REQUIRE (instance != nullptr);

    instance->enableAllBuses();
    instance->prepareToPlay (sampleRate, blockSize);
    REQUIRE (instance->getTotalNumOutputChannels() == 2);
    return instance;
}

juce::AudioProcessorParameter* findParameter (juce::AudioProcessor& processor, const juce::String& name)
{
    for (auto* parameter : processor.getParameters())
        if (parameter->getName (128) == name)
            return parameter;
    return nullptr;
}

/** Runs `buffer` (in place) through `processor` in blocks of blockSize; `midi` events are sample positions in
    the whole buffer. */
void process (juce::AudioProcessor& processor, juce::AudioBuffer<float>& buffer, const juce::MidiBuffer& midi = {})
{
    const auto channels = juce::jmax (processor.getTotalNumInputChannels(), processor.getTotalNumOutputChannels());
    REQUIRE (buffer.getNumChannels() == channels);
    juce::AudioBuffer<float> block (channels, blockSize);
    for (int start = 0; start < buffer.getNumSamples(); start += blockSize)
    {
        const auto length = juce::jmin (blockSize, buffer.getNumSamples() - start);
        block.setSize (channels, length, false, false, true);
        for (int ch = 0; ch < channels; ++ch)
            block.copyFrom (ch, 0, buffer, ch, start, length);

        juce::MidiBuffer blockMidi;
        blockMidi.addEvents (midi, start, length, -start);
        processor.processBlock (block, blockMidi);

        for (int ch = 0; ch < channels; ++ch)
            buffer.copyFrom (ch, start, block, ch, 0, length);
    }
}

double rms (const juce::AudioBuffer<float>& buffer, int channel, int start, int length)
{
    double sum = 0.0;
    for (int i = start; i < start + length; ++i)
    {
        const auto value = static_cast<double> (buffer.getSample (channel, i));
        sum += value * value;
    }
    return std::sqrt (sum / length);
}

/** Fundamental frequency from upward zero crossings (linearly interpolated) between `start` and the end. */
double zeroCrossingFrequency (const juce::AudioBuffer<float>& buffer, int channel, int start)
{
    std::vector<double> crossings;
    for (int i = start + 1; i < buffer.getNumSamples(); ++i)
    {
        const auto previous = static_cast<double> (buffer.getSample (channel, i - 1));
        const auto current = static_cast<double> (buffer.getSample (channel, i));
        if (previous < 0.0 && current >= 0.0)
            crossings.push_back ((i - 1) + previous / (previous - current));
    }
    if (crossings.size() < 2)
        return 0.0;
    return static_cast<double> (crossings.size() - 1) * sampleRate / (crossings.back() - crossings.front());
}

juce::AudioBuffer<float> sine (int channels, int length, double frequency, float amplitude)
{
    juce::AudioBuffer<float> buffer (channels, length);
    for (int i = 0; i < length; ++i)
        for (int ch = 0; ch < channels; ++ch)
            buffer.setSample (ch, i,
                              amplitude * static_cast<float> (std::sin (juce::MathConstants<double>::twoPi * frequency *
                                                                        i / sampleRate)));
    return buffer;
}

/** Renders `seconds` of note 69 (A4) at `velocity` through `synth`. */
juce::AudioBuffer<float> renderA4 (juce::AudioProcessor& synth, juce::uint8 velocity, double seconds = 1.0)
{
    juce::AudioBuffer<float> buffer (2, static_cast<int> (seconds * sampleRate));
    buffer.clear();
    juce::MidiBuffer midi;
    midi.addEvent (juce::MidiMessage::noteOn (1, 69, velocity), 0);
    process (synth, buffer, midi);
    return buffer;
}
} // namespace

TEST_CASE ("T-038 AC2 VibeTestGain at -6 dB attenuates a 0 dBFS sine by 6.0 dB", "[plugins][vst3]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    auto gain = loadTestPlugin ("VibeTestGain");

    auto* gainDb = findParameter (*gain, "Gain");
    REQUIRE (gainDb != nullptr);
    CHECK (gainDb->getText (0.0f, 32) == "-60.0 dB");
    CHECK (gainDb->getText (1.0f, 32) == "12.0 dB");

    gainDb->setValueNotifyingHost (gainDb->getValueForText ("-6"));
    CHECK (gainDb->getCurrentValueAsText() == "-6.0 dB");

    const int length = static_cast<int> (sampleRate);  // 1 s
    const auto input = sine (2, length, 1000.0, 1.0f); // 0 dBFS peak
    auto output = input;
    process (*gain, output);

    // Skip the first blocks: the parameter change reaches the plugin with the first block, which ramps to it.
    const int start = 4 * blockSize;
    for (int ch = 0; ch < 2; ++ch)
    {
        const auto attenuationDb =
            20.0 * std::log10 (rms (input, ch, start, length - start) / rms (output, ch, start, length - start));
        INFO ("channel " << ch << " attenuation " << attenuationDb << " dB");
        CHECK (std::abs (attenuationDb - 6.0) <= 0.05);
    }

    gain->releaseResources();
}

TEST_CASE ("T-038 VibeTestGain restores gainDb from its saved state", "[plugins][vst3]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    juce::MemoryBlock saved;
    {
        auto gain = loadTestPlugin ("VibeTestGain");
        auto* gainDb = findParameter (*gain, "Gain");
        REQUIRE (gainDb != nullptr);
        gainDb->setValueNotifyingHost (gainDb->getValueForText ("-24"));
        gain->getStateInformation (saved);
        gain->releaseResources();
    }
    REQUIRE (saved.getSize() > 0);

    auto restored = loadTestPlugin ("VibeTestGain");
    auto* gainDb = findParameter (*restored, "Gain");
    REQUIRE (gainDb != nullptr);
    CHECK (gainDb->getCurrentValueAsText() == "0.0 dB");
    restored->setStateInformation (saved.getData(), static_cast<int> (saved.getSize()));
    CHECK (gainDb->getCurrentValueAsText() == "-24.0 dB");
    restored->releaseResources();
}

TEST_CASE ("T-038 AC3 note A4 through VibeTestSynth has a 440 Hz fundamental", "[plugins][vst3]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    auto synth = loadTestPlugin ("VibeTestSynth");
    CHECK (synth->acceptsMidi());
    CHECK (synth->getTotalNumInputChannels() == 0);

    const auto output = renderA4 (*synth, 127);
    for (int ch = 0; ch < 2; ++ch)
    {
        const auto frequency = zeroCrossingFrequency (output, ch, 0);
        INFO ("channel " << ch << " fundamental " << frequency << " Hz");
        CHECK (std::abs (frequency - 440.0) <= 2.0);
    }
    // Default program: gain 0.5, so velocity 127 peaks at 0.5.
    CHECK (std::abs (output.getMagnitude (0, 0, output.getNumSamples()) - 0.5f) < 0.001f);
    synth->releaseResources();
}

TEST_CASE ("T-038 VibeTestSynth is deterministic, velocity-scaled and has a gain parameter and two programs",
           "[plugins][vst3]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    auto synth = loadTestPlugin ("VibeTestSynth");

    const auto full = renderA4 (*synth, 127, 0.25);
    synth->reset();
    synth->prepareToPlay (sampleRate, blockSize);
    const auto again = renderA4 (*synth, 127, 0.25);
    for (int i = 0; i < full.getNumSamples(); ++i)
        if (!juce::exactlyEqual (full.getSample (0, i), again.getSample (0, i)))
            FAIL ("renders differ at sample " << i);

    synth->prepareToPlay (sampleRate, blockSize);
    const auto half = renderA4 (*synth, 64, 0.25);
    const auto ratio = half.getMagnitude (0, 0, half.getNumSamples()) / full.getMagnitude (0, 0, full.getNumSamples());
    CHECK (std::abs (ratio - 64.0f / 127.0f) < 0.001f);

    REQUIRE (findParameter (*synth, "Gain") != nullptr);
    REQUIRE (synth->getNumPrograms() == 2);
    CHECK (synth->getProgramName (0) == "Default");
    CHECK (synth->getProgramName (1) == "Quiet");
    synth->releaseResources();
}
