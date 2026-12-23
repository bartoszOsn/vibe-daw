#include "vibe/audio/BuiltinSynth.h"

#include "vibe/audio/AutomationState.h"

#include <algorithm>
#include <cmath>
#include <memory>

namespace vibe::audio
{
namespace
{
constexpr double twoPi = 6.283185307179586476925286766559;
constexpr double pi = 3.1415926535897932384626433832795;

/** Oscillator level of one voice at velocity 127, before the filter and envelope (-6 dBFS). */
constexpr double maxVoiceGain = 0.5;

/** PolyBLEP residual that removes most of the aliasing of a naive sawtooth step. */
double polyBlep (double t, double dt) noexcept
{
    if (t < dt)
    {
        const auto x = t / dt;
        return x + x - x * x - 1.0;
    }
    if (t > 1.0 - dt)
    {
        const auto x = (t - 1.0) / dt;
        return x * x + x + x + 1.0;
    }
    return 0.0;
}

/** An AutomatableParameter with a unit label (Tracktion's base class reports none). */
class LabelledParameter final : public tracktion::AutomatableParameter
{
public:
    LabelledParameter (const juce::String& id, const juce::String& name, tracktion::AutomatableEditItem& owner,
                       juce::NormalisableRange<float> range, juce::String unitLabel)
        : AutomatableParameter (id, name, owner, range)
        , label (std::move (unitLabel))
    {
    }

    juce::String getLabel() override { return label; }

private:
    const juce::String label;
};

double noteToHz (int note) noexcept
{
    return 440.0 * std::pow (2.0, (note - 69) / 12.0);
}
} // namespace

const char* BuiltinSynthPlugin::xmlTypeName = "vibeSynth";
const char* BuiltinSynthPlugin::levelParameterId = "level";

const juce::Identifier& BuiltinSynthPlugin::levelDbProperty()
{
    static const juce::Identifier id ("vibeLevelDb");
    return id;
}

BuiltinSynthPlugin::BuiltinSynthPlugin (tracktion::PluginCreationInfo info)
    : tracktion::Plugin (info)
{
    // Reference counted: the Ptr owns the parameter (as in Tracktion's Plugin::addParam).
    levelParam = std::make_unique<LabelledParameter> (levelParameterId, "Level", *this,
                                                      juce::NormalisableRange<float> (minLevelDb, maxLevelDb), "dB")
                     .release();
    levelParam->valueToStringFunction = [] (float value) { return juce::String (value, 1) + " dB"; };
    levelParam->stringToValueFunction = [] (const juce::String& text)
    { return text.retainCharacters ("0123456789.-+eE").getFloatValue(); };
    addAutomatableParameter (levelParam);
    // The property always exists (written without undo here): undoing the first change then restores the old
    // value instead of removing the property, and the parameter's write-back of that value records nothing
    // (recording during undo is not allowed).
    if (!state.hasProperty (levelDbProperty()))
        state.setProperty (levelDbProperty(), 0.0f, nullptr);
    levelDb.referTo (state, levelDbProperty(), getUndoManager(), 0.0f);
    levelParam->attachToCurrentValue (levelDb);
}

BuiltinSynthPlugin::~BuiltinSynthPlugin()
{
    notifyListenersOfDeletion();
    levelParam->detachFromCurrentValue();
}

void BuiltinSynthPlugin::valueTreePropertyChanged (juce::ValueTree& tree, const juce::Identifier& property)
{
    // Undo/redo and loading change the property, not the parameter: bring the parameter (which the audio thread
    // reads) up to date. Setting the parameter writes the same value back, which records nothing.
    if (tree == state && property == levelDbProperty())
    {
        storedValueChanged (*levelParam, levelDb); // T-077
    }
    tracktion::Plugin::valueTreePropertyChanged (tree, property);
}

void BuiltinSynthPlugin::restorePluginStateFromValueTree (const juce::ValueTree& source)
{
    // Explicit 0 dB default: copyPropertiesToCachedValues would resetToDefault() a missing property, removing it
    // from the state, but the property must always exist (see the constructor).
    levelDb = static_cast<float> (source.getProperty (levelDbProperty(), 0.0f));
    applyStoredValue (*levelParam, levelDb.get());
}

void BuiltinSynthPlugin::initialise (const tracktion::PluginInitialisationInfo& info)
{
    requestedSampleRate.store (info.sampleRate);
    resetRequested.store (true);
}

void BuiltinSynthPlugin::deinitialise()
{
    resetRequested.store (true);
}

void BuiltinSynthPlugin::reset()
{
    resetRequested.store (true);
}

void BuiltinSynthPlugin::midiPanic()
{
    resetRequested.store (true);
}

void BuiltinSynthPlugin::resetVoices() noexcept
{
    voices.fill (Voice{});
    noteCounter = 0;
}

void BuiltinSynthPlugin::prepare (double newSampleRate) noexcept
{
    currentRate = newSampleRate > 0.0 ? newSampleRate : 44100.0;
    attackStep = 1.0 / std::max (1.0, attackSeconds * currentRate);
    decayStep = (1.0 - sustainLevel) / std::max (1.0, decaySeconds * currentRate);
    releaseSamples = std::max (1.0, releaseSeconds * currentRate);

    // Topology-preserving-transform state-variable filter (Zavalishin / Simper), low-pass output, Q = 1/sqrt(2).
    const auto cutoff = std::min (filterCutoffHz, 0.45 * currentRate);
    const auto g = std::tan (pi * cutoff / currentRate);
    const auto k = std::sqrt (2.0);
    filterA1 = 1.0 / (1.0 + g * (g + k));
    filterA2 = g * filterA1;
    filterA3 = g * filterA2;

    levelGain.reset (currentRate, levelSmoothingSeconds);
    levelGain.setCurrentAndTargetValue (juce::Decibels::decibelsToGain (levelParam->getCurrentValue()));
}

void BuiltinSynthPlugin::startNote (int note, float velocity) noexcept
{
    // A free voice, else the oldest one (deterministic: by start order, ties impossible).
    auto* target = &voices.front();
    for (auto& voice : voices)
    {
        if (voice.stage == Stage::idle)
        {
            target = &voice;
            break;
        }
        if (voice.startOrder < target->startOrder)
            target = &voice;
    }

    Voice voice;
    voice.stage = Stage::attack;
    voice.note = note;
    voice.held = true;
    voice.startOrder = ++noteCounter;
    voice.gain = maxVoiceGain * std::clamp (static_cast<double> (velocity), 0.0, 1.0);
    voice.phaseIncrement = std::min (noteToHz (note), 0.45 * currentRate) / currentRate;
    *target = voice;
}

void BuiltinSynthPlugin::releaseNote (int note) noexcept
{
    for (auto& voice : voices)
    {
        if (voice.stage != Stage::idle && voice.stage != Stage::release && voice.held && voice.note == note)
        {
            voice.held = false;
            voice.stage = Stage::release;
            voice.releaseStep = voice.level / releaseSamples;
        }
    }
}

void BuiltinSynthPlugin::releaseAll() noexcept
{
    for (auto& voice : voices)
    {
        if (voice.stage != Stage::idle && voice.stage != Stage::release)
        {
            voice.held = false;
            voice.stage = Stage::release;
            voice.releaseStep = voice.level / releaseSamples;
        }
    }
}

void BuiltinSynthPlugin::handleMidi (const juce::MidiMessage& message) noexcept
{
    if (message.isNoteOn())
        startNote (message.getNoteNumber(), message.getFloatVelocity());
    else if (message.isNoteOff())
        releaseNote (message.getNoteNumber());
    else if (message.isAllNotesOff() || message.isAllSoundOff())
        releaseAll();
}

double BuiltinSynthPlugin::nextSample (Voice& voice) noexcept
{
    switch (voice.stage)
    {
    case Stage::idle:
        return 0.0;
    case Stage::attack:
        voice.level += attackStep;
        if (voice.level >= 1.0)
        {
            voice.level = 1.0;
            voice.stage = Stage::decay;
        }
        break;
    case Stage::decay:
        voice.level -= decayStep;
        if (voice.level <= sustainLevel)
        {
            voice.level = sustainLevel;
            voice.stage = Stage::sustain;
        }
        break;
    case Stage::sustain:
        break;
    case Stage::release:
        voice.level -= voice.releaseStep;
        if (voice.level <= 0.0)
        {
            voice = Voice{};
            return 0.0;
        }
        break;
    }

    const auto t = voice.phase;
    const auto dt = voice.phaseIncrement;
    const auto saw = 2.0 * t - 1.0 - polyBlep (t, dt);
    const auto sine = std::sin (twoPi * t);
    const auto oscillator = 0.6 * saw + 0.4 * sine;

    voice.phase += dt;
    if (voice.phase >= 1.0)
        voice.phase -= 1.0;

    const auto v3 = oscillator - voice.filterIc2;
    const auto v1 = filterA1 * voice.filterIc1 + filterA2 * v3;
    const auto v2 = voice.filterIc2 + filterA2 * voice.filterIc1 + filterA3 * v3;
    voice.filterIc1 = 2.0 * v1 - voice.filterIc1;
    voice.filterIc2 = 2.0 * v2 - voice.filterIc2;

    return v2 * voice.gain * voice.level;
}

void BuiltinSynthPlugin::render (juce::AudioBuffer<float>& buffer, int startSample, int numSamples) noexcept
{
    if (numSamples <= 0)
        return;

    const auto numChannels = std::min (buffer.getNumChannels(), 2);
    auto* left = buffer.getWritePointer (0, startSample);
    auto* right = numChannels > 1 ? buffer.getWritePointer (1, startSample) : nullptr;

    for (auto& voice : voices)
    {
        if (voice.stage == Stage::idle)
            continue;

        for (int i = 0; i < numSamples; ++i)
        {
            const auto value = static_cast<float> (nextSample (voice));
            left[i] += value;
            if (right != nullptr)
                right[i] += value;
        }
    }
}

void BuiltinSynthPlugin::applyToBuffer (const tracktion::PluginRenderContext& context)
{
    if (context.destBuffer == nullptr || context.bufferNumSamples <= 0)
        return;

    SCOPED_REALTIME_CHECK

    if (resetRequested.exchange (false))
    {
        resetVoices();
        prepare (requestedSampleRate.load());
    }

    auto& buffer = *context.destBuffer;
    const auto start = context.bufferStartSample;
    const auto numSamples = context.bufferNumSamples;

    // An instrument replaces whatever audio reaches it.
    for (int channel = 0; channel < buffer.getNumChannels(); ++channel)
        buffer.clear (channel, start, numSamples);

    int done = 0;
    if (auto* midi = context.bufferForMidiMessages)
    {
        if (midi->isAllNotesOff)
            releaseAll();

        for (const auto& message : *midi)
        {
            // Timestamps are seconds relative to the start of this block.
            const auto seconds = message.getTimeStamp() + context.midiBufferOffset;
            const auto at = std::clamp (static_cast<int> (std::llround (seconds * currentRate)), done, numSamples);
            render (buffer, start + done, at - done);
            done = at;
            handleMidi (message);
        }
    }

    render (buffer, start + done, numSamples - done);
    applyLevel (buffer, start, numSamples);
}

void BuiltinSynthPlugin::applyLevel (juce::AudioBuffer<float>& buffer, int startSample, int numSamples) noexcept
{
    const auto target = juce::Decibels::decibelsToGain (levelParam->getCurrentValue());
    levelGain.setTargetValue (target);
    const auto numChannels = buffer.getNumChannels();

    if (!levelGain.isSmoothing())
    {
        // 0 dB is exactly unity: leave the buffer untouched (bit-exact renders at the default level).
        if (!juce::exactlyEqual (target, 1.0f))
            for (int channel = 0; channel < numChannels; ++channel)
                buffer.applyGain (channel, startSample, numSamples, target);
        return;
    }

    // Every channel follows the same ramp: run a copy of the smoother per channel, then keep the advanced copy.
    auto ramp = levelGain;
    for (int channel = 0; channel < numChannels; ++channel)
    {
        ramp = levelGain;
        auto* samples = buffer.getWritePointer (channel, startSample);
        for (int i = 0; i < numSamples; ++i)
            samples[i] *= ramp.getNextValue();
    }
    if (numChannels > 0)
        levelGain = ramp;
    else
        levelGain.skip (numSamples);
}
} // namespace vibe::audio
