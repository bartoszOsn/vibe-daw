#include "vibe/audio/BuiltinEffects.h"

#include "vibe/audio/AutomationState.h"

#include <algorithm>
#include <cmath>

namespace vibe::audio
{
namespace
{
constexpr double pi = 3.1415926535897932384626433832795;
constexpr double twoPi = 2.0 * pi;

/** The plain value range of a spec: linear, skewed so that centreValue is at 0.5, or whole steps for choices. */
juce::NormalisableRange<float> rangeOf (const EffectParameterSpec& spec)
{
    if (!spec.choices.empty())
        return {spec.minValue, spec.maxValue, 1.0f};
    juce::NormalisableRange<float> range (spec.minValue, spec.maxValue);
    if (spec.centreValue > spec.minValue && spec.centreValue < spec.maxValue)
        range.setSkewForCentre (spec.centreValue);
    return range;
}

juce::String textOf (const EffectParameterSpec& spec, float value)
{
    if (!spec.choices.empty())
    {
        const auto index = static_cast<std::size_t> (std::clamp (static_cast<int> (std::lround (value - spec.minValue)),
                                                                 0, static_cast<int> (spec.choices.size()) - 1));
        return spec.choices[index];
    }
    const juce::String unit (spec.unit);
    return juce::String (value, spec.decimals) + (unit.isEmpty() ? juce::String() : " " + unit);
}

/** An effect parameter: unit label, display text from the spec, whole steps for a choice parameter. */
class EffectParameter final : public tracktion::AutomatableParameter
{
public:
    EffectParameter (const EffectParameterSpec& specToUse, tracktion::AutomatableEditItem& owner)
        : AutomatableParameter (specToUse.id, specToUse.name, owner, rangeOf (specToUse))
        , spec (specToUse)
    {
        valueToStringFunction = [s = spec] (float value) { return textOf (s, value); };
        stringToValueFunction = [s = spec] (const juce::String& text)
        {
            for (std::size_t i = 0; i < s.choices.size(); ++i)
                if (text.trim().equalsIgnoreCase (s.choices[i]))
                    return s.minValue + static_cast<float> (i);
            return text.retainCharacters ("0123456789.-+eE").getFloatValue();
        };
    }

    ~EffectParameter() override { notifyListenersOfDeletion(); }

    juce::String getLabel() override { return spec.unit; }

    bool isDiscrete() const override { return !spec.choices.empty(); }
    int getNumberOfStates() const override { return static_cast<int> (spec.choices.size()); }
    float getValueForState (int state) const override { return spec.minValue + static_cast<float> (state); }
    int getStateForValue (float value) const override
    {
        return std::clamp (static_cast<int> (std::lround (value - spec.minValue)), 0,
                           std::max (0, getNumberOfStates() - 1));
    }
    float snapToState (float value) const override
    {
        return isDiscrete() ? getValueForState (getStateForValue (value)) : value;
    }
    juce::StringArray getAllLabels() const override
    {
        juce::StringArray labels;
        for (const auto* choice : spec.choices)
            labels.add (choice);
        return labels;
    }

private:
    const EffectParameterSpec spec;
};

/** Smoothing coefficient of a one-pole stage with this time constant. */
double coefficient (double milliseconds, double sampleRate) noexcept
{
    const auto samples = std::max (milliseconds * 0.001 * sampleRate, 1.0e-3);
    return std::exp (-1.0 / samples);
}

/** Ramp time of smoothed gains (mix, feedback, makeup, chorus depth): no zipper noise on a change. */
constexpr double gainRampSeconds = 0.02;

int channelsToProcess (const tracktion::PluginRenderContext& context) noexcept
{
    return std::min (2, context.destBuffer->getNumChannels());
}

// Spec tables (ids, units and ranges are documented in BuiltinEffects.h and the device.addEffect schema).
const std::array<EffectParameterSpec, 5> compressorSpecs{{
    {"threshold", "Threshold", "dB", -60.0f, 0.0f, -20.0f, 0.0f, 1},
    {"ratio", "Ratio", "", 1.0f, 20.0f, 4.0f, 4.0f, 2},
    {"attack", "Attack", "ms", 0.1f, 100.0f, 10.0f, 10.0f, 2},
    {"release", "Release", "ms", 10.0f, 1000.0f, 100.0f, 100.0f, 1},
    {"makeup", "Makeup", "dB", 0.0f, 24.0f, 0.0f, 0.0f, 1},
}};

const std::array<EffectParameterSpec, 4> reverbSpecs{{
    {"size", "Size", "%", 0.0f, 100.0f, 50.0f, 0.0f, 0},
    {"damping", "Damping", "%", 0.0f, 100.0f, 50.0f, 0.0f, 0},
    {"width", "Width", "%", 0.0f, 100.0f, 100.0f, 0.0f, 0},
    {"mix", "Mix", "%", 0.0f, 100.0f, 25.0f, 0.0f, 0},
}};

const std::array<EffectParameterSpec, 3> delaySpecs{{
    {"time", "Time", "ms", 1.0f, BuiltinDelayPlugin::maxTimeMs, 250.0f, 250.0f, 1},
    {"feedback", "Feedback", "%", 0.0f, 95.0f, 35.0f, 0.0f, 0},
    {"mix", "Mix", "%", 0.0f, 100.0f, 30.0f, 0.0f, 0},
}};

const std::array<EffectParameterSpec, 3> chorusSpecs{{
    {"rate", "Rate", "Hz", 0.05f, 5.0f, 0.8f, 1.0f, 2},
    {"depth", "Depth", "ms", 0.0f, static_cast<float> (BuiltinChorusPlugin::maxDepthMs), 3.0f, 0.0f, 2},
    {"mix", "Mix", "%", 0.0f, 100.0f, 50.0f, 0.0f, 0},
}};

constexpr std::array<const char*, 2> filterModes{"Low-pass", "High-pass"};

const std::array<EffectParameterSpec, 3> filterSpecs{{
    {"mode", "Mode", "", 0.0f, 1.0f, 0.0f, 0.0f, 0, filterModes, schema::ParameterType::choice},
    {"cutoff", "Cutoff", "Hz", 20.0f, 20000.0f, 1000.0f, 1000.0f, 1, {}, schema::ParameterType::frequency},
    {"resonance", "Resonance", "", 0.5f, 10.0f, 0.707f, 2.0f, 3},
}};
} // namespace

//==============================================================================
BuiltinEffectPlugin::BuiltinEffectPlugin (tracktion::PluginCreationInfo info,
                                          std::span<const EffectParameterSpec> specTable)
    : tracktion::Plugin (info)
    , specs (specTable.begin(), specTable.end())
{
    for (const auto& spec : specs)
    {
        // State property "vibe" + id with the first letter capitalised, e.g. "vibeThreshold".
        const juce::String id (spec.id);
        const juce::Identifier property ("vibe" + id.substring (0, 1).toUpperCase() + id.substring (1));
        properties.push_back (property);

        // The property always exists (written without undo here): undoing the first change then restores the
        // old value instead of removing the property (see BuiltinSynthPlugin).
        if (!state.hasProperty (property))
            state.setProperty (property, spec.defaultValue, nullptr);
        auto cached = std::make_unique<juce::CachedValue<float>> (state, property, getUndoManager(), spec.defaultValue);

        // Reference counted: the Ptr owns the parameter (as in Tracktion's Plugin::addParam).
        tracktion::AutomatableParameter::Ptr parameter = std::make_unique<EffectParameter> (spec, *this).release();
        addAutomatableParameter (parameter);
        parameter->attachToCurrentValue (*cached);
        values.push_back (std::move (cached));
        parameters.push_back (parameter);
    }
}

BuiltinEffectPlugin::~BuiltinEffectPlugin()
{
    for (auto& parameter : parameters)
        parameter->detachFromCurrentValue();
}

void BuiltinEffectPlugin::valueTreePropertyChanged (juce::ValueTree& tree, const juce::Identifier& property)
{
    // Undo/redo and loading change the property, not the parameter: bring the parameter (read by the audio thread)
    // up to date. Setting the parameter writes the same value back, which records nothing.
    if (tree == state)
    {
        // (Only parameters already created: the constructor writes missing properties before creating each.)
        for (std::size_t i = 0; i < parameters.size(); ++i)
        {
            if (properties[i] == property)
            {
                storedValueChanged (*parameters[i], *values[i]); // T-077
            }
        }
    }
    tracktion::Plugin::valueTreePropertyChanged (tree, property);
}

void BuiltinEffectPlugin::restorePluginStateFromValueTree (const juce::ValueTree& source)
{
    // Explicit defaults: copyPropertiesToCachedValues would reset a missing property, removing it from the state.
    for (std::size_t i = 0; i < specs.size(); ++i)
    {
        *values[i] = static_cast<float> (source.getProperty (properties[i], specs[i].defaultValue));
        applyStoredValue (*parameters[i], values[i]->get());
    }
}

juce::CachedValue<float>* BuiltinEffectPlugin::storedValueOf (const tracktion::AutomatableParameter& parameter)
{
    for (std::size_t i = 0; i < parameters.size(); ++i)
        if (parameters[i].get() == &parameter)
            return values[i].get();
    return nullptr;
}

const EffectParameterSpec* BuiltinEffectPlugin::specOf (const tracktion::AutomatableParameter& parameter) const noexcept
{
    for (std::size_t i = 0; i < parameters.size(); ++i)
        if (parameters[i].get() == &parameter)
            return &specs[i];
    return nullptr;
}

//==============================================================================
const char* BuiltinEqPlugin::xmlTypeName = "vibeEq";

BuiltinEqPlugin::BuiltinEqPlugin (tracktion::PluginCreationInfo info)
    : tracktion::EqualiserPlugin (info)
{
    loQValue.setDefault (shelfQ);
    hiQValue.setDefault (shelfQ);

    // Every property exists from creation (written without undo), with the defaults above for new devices, so
    // undoing the first change restores a value instead of removing the property.
    for (auto [cached, parameter] : pairs())
    {
        if (!state.hasProperty (cached->getPropertyID()))
            state.setProperty (cached->getPropertyID(), cached->getDefault(), nullptr);
        cached->forceUpdateOfCachedValue();
        parameter->updateFromAttachedValue();
    }
    state.addListener (&stateListener);
}

BuiltinEqPlugin::~BuiltinEqPlugin()
{
    state.removeListener (&stateListener);
}

std::array<std::pair<juce::CachedValue<float>*, tracktion::AutomatableParameter*>, 12> BuiltinEqPlugin::pairs()
{
    return {{{&loFreqValue, loFreq.get()},
             {&loGainValue, loGain.get()},
             {&loQValue, loQ.get()},
             {&midFreqValue1, midFreq1.get()},
             {&midGainValue1, midGain1.get()},
             {&midQValue1, midQ1.get()},
             {&midFreqValue2, midFreq2.get()},
             {&midGainValue2, midGain2.get()},
             {&midQValue2, midQ2.get()},
             {&hiFreqValue, hiFreq.get()},
             {&hiGainValue, hiGain.get()},
             {&hiQValue, hiQ.get()}}};
}

void BuiltinEqPlugin::StateListener::valueTreePropertyChanged (juce::ValueTree& tree, const juce::Identifier& property)
{
    if (tree != owner.state)
        return;
    for (auto [cached, parameter] : owner.pairs())
    {
        if (cached->getPropertyID() == property)
        {
            storedValueChanged (*parameter, *cached); // T-077
        }
    }
}

juce::CachedValue<float>* BuiltinEqPlugin::storedValueOf (const tracktion::AutomatableParameter& parameter)
{
    for (auto [cached, candidate] : pairs())
        if (candidate == &parameter)
            return cached;
    return nullptr;
}

//==============================================================================
const char* BuiltinCompressorPlugin::xmlTypeName = "vibeCompressor";

BuiltinCompressorPlugin::BuiltinCompressorPlugin (tracktion::PluginCreationInfo info)
    : BuiltinEffectPlugin (info, compressorSpecs)
{
    displayName = getPluginName();
}

BuiltinCompressorPlugin::~BuiltinCompressorPlugin()
{
    notifyListenersOfDeletion();
}

void BuiltinCompressorPlugin::initialise (const tracktion::PluginInitialisationInfo& info)
{
    rate = info.sampleRate > 0.0 ? info.sampleRate : 44100.0;
    makeupDb.reset (rate, gainRampSeconds);
    resetRequested.store (true);
}

void BuiltinCompressorPlugin::reset()
{
    resetRequested.store (true);
}

void BuiltinCompressorPlugin::applyToBuffer (const tracktion::PluginRenderContext& context)
{
    if (context.destBuffer == nullptr)
        return;
    if (resetRequested.exchange (false))
    {
        releaseState = attackState = 0.0;
        makeupDb.setCurrentAndTargetValue (static_cast<double> (value (makeup))); // no ramp from a stale value
    }
    makeupDb.setTargetValue (static_cast<double> (value (makeup)));

    const auto thresholdDb = static_cast<double> (value (threshold));
    const auto slope = 1.0 - 1.0 / std::max (1.0, static_cast<double> (value (ratio)));
    const auto attackCoefficient = coefficient (value (attack), rate);
    const auto releaseCoefficient = coefficient (value (release), rate);

    auto& buffer = *context.destBuffer;
    const auto channels = channelsToProcess (context);
    if (channels == 0)
        return;
    const auto start = context.bufferStartSample;
    for (int i = 0; i < context.bufferNumSamples; ++i)
    {
        double peak = 0.0;
        for (int ch = 0; ch < channels; ++ch)
            peak = std::max (peak, static_cast<double> (std::abs (buffer.getSample (ch, start + i))));

        const auto levelDb = peak > 1.0e-9 ? 20.0 * std::log10 (peak) : -180.0;
        const auto target = levelDb > thresholdDb ? (levelDb - thresholdDb) * slope : 0.0;
        releaseState = std::max (target, releaseCoefficient * releaseState + (1.0 - releaseCoefficient) * target);
        attackState = attackCoefficient * attackState + (1.0 - attackCoefficient) * releaseState;
        if (attackState < 1.0e-12)
            attackState = 0.0; // no denormals while idle

        const auto gain = static_cast<float> (std::pow (10.0, (makeupDb.getNextValue() - attackState) / 20.0));
        for (int ch = 0; ch < channels; ++ch)
            buffer.setSample (ch, start + i, buffer.getSample (ch, start + i) * gain);
    }
}

//==============================================================================
const char* BuiltinReverbPlugin::xmlTypeName = "vibeReverb";

BuiltinReverbPlugin::BuiltinReverbPlugin (tracktion::PluginCreationInfo info)
    : BuiltinEffectPlugin (info, reverbSpecs)
{
    displayName = getPluginName();
}

BuiltinReverbPlugin::~BuiltinReverbPlugin()
{
    notifyListenersOfDeletion();
}

juce::Reverb::Parameters BuiltinReverbPlugin::currentParameters() const noexcept
{
    // juce::Reverb scales wetLevel by 3 and dryLevel by 2 internally.
    const auto mixAmount = value (mix) / 100.0f;
    juce::Reverb::Parameters parameters;
    parameters.roomSize = value (size) / 100.0f;
    parameters.damping = value (damping) / 100.0f;
    parameters.width = value (width) / 100.0f;
    parameters.wetLevel = mixAmount / 3.0f;
    parameters.dryLevel = (1.0f - mixAmount) / 2.0f;
    parameters.freezeMode = 0.0f;
    return parameters;
}

void BuiltinReverbPlugin::initialise (const tracktion::PluginInitialisationInfo& info)
{
    // Parameters first: setSampleRate() then starts the smoothed gains at their targets (no fade-in).
    reverb.setParameters (currentParameters());
    reverb.setSampleRate (info.sampleRate > 0.0 ? info.sampleRate : 44100.0);
    resetRequested.store (true);
}

void BuiltinReverbPlugin::reset()
{
    resetRequested.store (true);
}

void BuiltinReverbPlugin::applyToBuffer (const tracktion::PluginRenderContext& context)
{
    if (context.destBuffer == nullptr)
        return;
    if (resetRequested.exchange (false))
        reverb.reset();

    // juce::Reverb ramps its wet/dry gains, damping and feedback itself (SmoothedValue, 10 ms): a mix change
    // does not click.
    const auto parameters = currentParameters();
    const auto& current = reverb.getParameters();
    if (!juce::exactlyEqual (parameters.roomSize, current.roomSize) ||
        !juce::exactlyEqual (parameters.damping, current.damping) ||
        !juce::exactlyEqual (parameters.width, current.width) ||
        !juce::exactlyEqual (parameters.wetLevel, current.wetLevel) ||
        !juce::exactlyEqual (parameters.dryLevel, current.dryLevel))
        reverb.setParameters (parameters);

    auto& buffer = *context.destBuffer;
    const auto start = context.bufferStartSample;
    const auto num = context.bufferNumSamples;
    if (buffer.getNumChannels() >= 2)
        reverb.processStereo (buffer.getWritePointer (0, start), buffer.getWritePointer (1, start), num);
    else if (buffer.getNumChannels() == 1)
        reverb.processMono (buffer.getWritePointer (0, start), num);
}

//==============================================================================
const char* BuiltinDelayPlugin::xmlTypeName = "vibeDelay";

BuiltinDelayPlugin::BuiltinDelayPlugin (tracktion::PluginCreationInfo info)
    : BuiltinEffectPlugin (info, delaySpecs)
{
    displayName = getPluginName();
}

BuiltinDelayPlugin::~BuiltinDelayPlugin()
{
    notifyListenersOfDeletion();
}

double BuiltinDelayPlugin::getTailLength() const
{
    // Until the repeats fall below -60 dB: n repeats with feedback^n = 0.001.
    const auto feedbackGain = std::clamp (static_cast<double> (value (feedback)) / 100.0, 0.0, 0.95);
    const auto repeats = feedbackGain > 0.0 ? std::ceil (std::log (0.001) / std::log (feedbackGain)) : 1.0;
    return static_cast<double> (value (time)) * 0.001 * repeats;
}

void BuiltinDelayPlugin::initialise (const tracktion::PluginInitialisationInfo& info)
{
    rate = info.sampleRate > 0.0 ? info.sampleRate : 44100.0;
    const auto length = static_cast<std::size_t> (std::ceil (maxTimeMs * 0.001 * rate)) + 2;
    // Message thread; the audio thread does not run this plugin while it is initialised.
    for (auto& line : lines)
        line.assign (length, 0.0f);
    writePosition = 0;
    delaySamples.reset (rate, timeRampSeconds);
    feedbackGain.reset (rate, gainRampSeconds);
    mixAmount.reset (rate, gainRampSeconds);
    resetRequested.store (true);
}

void BuiltinDelayPlugin::reset()
{
    resetRequested.store (true);
}

void BuiltinDelayPlugin::applyToBuffer (const tracktion::PluginRenderContext& context)
{
    if (context.destBuffer == nullptr || lines[0].empty())
        return;

    const auto length = static_cast<int> (lines[0].size());
    // (time * rate / 1000: whole samples stay exact, e.g. 100 ms at 48 kHz = 4800.)
    const auto targetDelay =
        std::clamp (static_cast<double> (value (time)) * rate / 1000.0, 1.0, static_cast<double> (length - 2));
    const auto targetFeedback = value (feedback) / 100.0f;
    const auto targetMix = value (mix) / 100.0f;
    if (resetRequested.exchange (false))
    {
        for (auto& line : lines)
            std::fill (line.begin(), line.end(), 0.0f);
        writePosition = 0;
        // Start at the set values: no ramp after initialise or reset.
        delaySamples.setCurrentAndTargetValue (targetDelay);
        feedbackGain.setCurrentAndTargetValue (targetFeedback);
        mixAmount.setCurrentAndTargetValue (targetMix);
    }
    delaySamples.setTargetValue (targetDelay);
    feedbackGain.setTargetValue (targetFeedback);
    mixAmount.setTargetValue (targetMix);

    auto& buffer = *context.destBuffer;
    const auto channels = channelsToProcess (context);
    if (channels == 0)
        return;
    const auto start = context.bufferStartSample;
    for (int i = 0; i < context.bufferNumSamples; ++i)
    {
        // Linear interpolation between two samples: a gliding time moves the read position smoothly.
        auto readPosition = static_cast<double> (writePosition) - delaySamples.getNextValue();
        if (readPosition < 0.0)
            readPosition += length;
        auto index = static_cast<int> (readPosition);
        if (index >= length) // readPosition rounded up to length
            index -= length;
        const auto fraction = static_cast<float> (readPosition - std::floor (readPosition));
        const auto next = index + 1 == length ? 0 : index + 1;
        const auto feedbackNow = feedbackGain.getNextValue();
        const auto wet = mixAmount.getNextValue();
        const auto dry = 1.0f - wet;

        for (int ch = 0; ch < channels; ++ch)
        {
            auto& line = lines[static_cast<std::size_t> (ch)];
            auto* data = buffer.getWritePointer (ch, start);
            const auto a = line[static_cast<std::size_t> (index)];
            const auto delayed = a + fraction * (line[static_cast<std::size_t> (next)] - a);
            const auto input = data[i];
            line[static_cast<std::size_t> (writePosition)] = input + feedbackNow * delayed;
            data[i] = dry * input + wet * delayed;
        }
        if (++writePosition == length)
            writePosition = 0;
    }
}

//==============================================================================
const char* BuiltinChorusPlugin::xmlTypeName = "vibeChorus";

BuiltinChorusPlugin::BuiltinChorusPlugin (tracktion::PluginCreationInfo info)
    : BuiltinEffectPlugin (info, chorusSpecs)
{
    displayName = getPluginName();
}

BuiltinChorusPlugin::~BuiltinChorusPlugin()
{
    notifyListenersOfDeletion();
}

void BuiltinChorusPlugin::initialise (const tracktion::PluginInitialisationInfo& info)
{
    sampleRate_ = info.sampleRate > 0.0 ? info.sampleRate : 44100.0;
    const auto length = static_cast<std::size_t> (std::ceil ((baseDelayMs + maxDepthMs) * 0.001 * sampleRate_)) + 4;
    for (auto& line : lines)
        line.assign (length, 0.0f);
    writePosition = 0;
    phase = 0.0;
    depthSamples.reset (sampleRate_, gainRampSeconds);
    mixAmount.reset (sampleRate_, gainRampSeconds);
    resetRequested.store (true);
}

void BuiltinChorusPlugin::reset()
{
    resetRequested.store (true);
}

void BuiltinChorusPlugin::applyToBuffer (const tracktion::PluginRenderContext& context)
{
    if (context.destBuffer == nullptr || lines[0].empty())
        return;
    const auto targetDepth = static_cast<double> (value (depth)) * 0.001 * sampleRate_;
    const auto targetMix = value (mix) / 100.0f;
    if (resetRequested.exchange (false))
    {
        for (auto& line : lines)
            std::fill (line.begin(), line.end(), 0.0f);
        writePosition = 0;
        phase = 0.0;
        // Start at the set values: no ramp after initialise or reset.
        depthSamples.setCurrentAndTargetValue (targetDepth);
        mixAmount.setCurrentAndTargetValue (targetMix);
    }
    depthSamples.setTargetValue (targetDepth);
    mixAmount.setTargetValue (targetMix);

    auto& buffer = *context.destBuffer;
    const auto start = context.bufferStartSample;
    const auto length = static_cast<int> (lines[0].size());
    const auto phaseIncrement = twoPi * static_cast<double> (value (rate)) / sampleRate_;
    const auto baseSamples = baseDelayMs * 0.001 * sampleRate_;

    // A mono buffer gets the left channel only; a stereo one both.
    const auto channels = channelsToProcess (context);
    float* data[2] = {channels > 0 ? buffer.getWritePointer (0, start) : nullptr,
                      channels > 1 ? buffer.getWritePointer (1, start) : nullptr};
    if (data[0] == nullptr)
        return;

    for (int i = 0; i < context.bufferNumSamples; ++i)
    {
        const auto depthNow = depthSamples.getNextValue();
        const auto wet = mixAmount.getNextValue();
        const auto dry = 1.0f - wet;
        for (int ch = 0; ch < channels; ++ch)
        {
            auto& line = lines[static_cast<std::size_t> (ch)];
            const auto input = data[ch][i];
            line[static_cast<std::size_t> (writePosition)] = input;

            const auto lfo = std::sin (phase + (ch == 1 ? pi / 2.0 : 0.0));
            const auto delay = baseSamples + depthNow * 0.5 * (1.0 + lfo);
            auto readPosition = static_cast<double> (writePosition) - delay;
            if (readPosition < 0.0)
                readPosition += length;
            auto index = static_cast<int> (readPosition);
            if (index >= length) // a tiny negative position + length can round to exactly length
                index -= length;
            const auto fraction = static_cast<float> (readPosition - std::floor (readPosition));
            const auto next = index + 1 == length ? 0 : index + 1;
            const auto delayed =
                line[static_cast<std::size_t> (index)] +
                fraction * (line[static_cast<std::size_t> (next)] - line[static_cast<std::size_t> (index)]);
            data[ch][i] = dry * input + wet * delayed;
        }
        if (++writePosition == length)
            writePosition = 0;
        phase += phaseIncrement;
        if (phase >= twoPi)
            phase -= twoPi;
    }
}

//==============================================================================
const char* BuiltinFilterPlugin::xmlTypeName = "vibeFilter";

BuiltinFilterPlugin::BuiltinFilterPlugin (tracktion::PluginCreationInfo info)
    : BuiltinEffectPlugin (info, filterSpecs)
{
    displayName = getPluginName();
}

BuiltinFilterPlugin::~BuiltinFilterPlugin()
{
    notifyListenersOfDeletion();
}

void BuiltinFilterPlugin::initialise (const tracktion::PluginInitialisationInfo& info)
{
    sampleRate_ = info.sampleRate > 0.0 ? info.sampleRate : 44100.0;
    resetRequested.store (true);
}

void BuiltinFilterPlugin::reset()
{
    resetRequested.store (true);
}

void BuiltinFilterPlugin::applyToBuffer (const tracktion::PluginRenderContext& context)
{
    if (context.destBuffer == nullptr)
        return;
    const auto maxCutoff = 0.49 * sampleRate_;
    const auto wanted = std::clamp (static_cast<double> (value (cutoff)), 20.0, maxCutoff);
    if (resetRequested.exchange (false))
    {
        ic1 = {};
        ic2 = {};
        cutoffHz.reset (sampleRate_, 0.02);
        cutoffHz.setCurrentAndTargetValue (wanted);
    }
    cutoffHz.setTargetValue (wanted);

    const bool highPass = value (mode) >= 0.5f;
    const auto k = 1.0 / std::max (0.5, static_cast<double> (value (resonance)));

    auto& buffer = *context.destBuffer;
    const auto channels = channelsToProcess (context);
    const auto start = context.bufferStartSample;

    double g = std::tan (pi * cutoffHz.getCurrentValue() / sampleRate_);
    for (int i = 0; i < context.bufferNumSamples; ++i)
    {
        if (cutoffHz.isSmoothing())
            g = std::tan (pi * cutoffHz.getNextValue() / sampleRate_);
        const auto a1 = 1.0 / (1.0 + g * (g + k));
        const auto a2 = g * a1;
        const auto a3 = g * a2;

        for (int ch = 0; ch < channels; ++ch)
        {
            const auto c = static_cast<std::size_t> (ch);
            const auto v0 = static_cast<double> (buffer.getSample (ch, start + i));
            const auto v3 = v0 - ic2[c];
            const auto v1 = a1 * ic1[c] + a2 * v3;
            const auto v2 = ic2[c] + a2 * ic1[c] + a3 * v3;
            ic1[c] = 2.0 * v1 - ic1[c];
            ic2[c] = 2.0 * v2 - ic2[c];
            const auto out = highPass ? v0 - k * v1 - v2 : v2;
            buffer.setSample (ch, start + i, static_cast<float> (out));
        }
    }
    for (auto& state : ic1)
        if (std::abs (state) < 1.0e-20)
            state = 0.0;
    for (auto& state : ic2)
        if (std::abs (state) < 1.0e-20)
            state = 0.0;
}

//==============================================================================
void registerBuiltinEffects (tracktion::PluginManager& pluginManager)
{
    pluginManager.createBuiltInType<BuiltinEqPlugin>();
    pluginManager.createBuiltInType<BuiltinCompressorPlugin>();
    pluginManager.createBuiltInType<BuiltinReverbPlugin>();
    pluginManager.createBuiltInType<BuiltinDelayPlugin>();
    pluginManager.createBuiltInType<BuiltinChorusPlugin>();
    pluginManager.createBuiltInType<BuiltinFilterPlugin>();
}
} // namespace vibe::audio
