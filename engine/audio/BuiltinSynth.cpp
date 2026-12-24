#include "vibe/audio/BuiltinSynth.h"

#include <algorithm>
#include <cmath>
#include <span>

namespace vibe::audio
{
namespace
{
constexpr double twoPi = 6.283185307179586476925286766559;
constexpr double pi = 3.1415926535897932384626433832795;

/** Oscillator level of one voice at velocity 127, before the filter and envelope (-6 dBFS). */
constexpr double maxVoiceGain = 0.5;

/** Oscillators and the cutoff stay below this part of the sample rate. */
constexpr double maxFrequencyRatio = 0.45;
constexpr double minCutoffHz = 10.0;

constexpr std::array<const char*, 4> waveformNames{"Sine", "Triangle", "Saw", "Square"};
constexpr std::array<const char*, 3> filterTypeNames{"Low-pass", "High-pass", "Band-pass"};

constexpr auto choice = schema::ParameterType::choice;
constexpr auto frequency = schema::ParameterType::frequency;
constexpr auto continuous = schema::ParameterType::continuous;

constexpr float maxEnvelopeMs = 10000.0f;
constexpr float centreEnvelopeMs = 300.0f;

// In the order of BuiltinSynthPlugin::Parameter. Except `level` the defaults are the sound of old projects, which do
// not store these parameters: never change them. New parameters need a default that leaves the sound as it is.
const std::array<ParameterSpec, BuiltinSynthPlugin::numParameters> synthSpecs{{
    {"level", "Level", "dB", -60.0f, 6.0f, 0.0f, 0.0f, 1, {}, continuous, false, "vibeLevelDb"},
    {"osc1Waveform", "Osc 1 Waveform", "", 0.0f, 3.0f, 2.0f, 0.0f, 0, waveformNames, choice},
    {"osc1Octave", "Osc 1 Octave", "oct", -3.0f, 3.0f, 0.0f, 0.0f, 0, {}, continuous, true},
    {"osc1Detune", "Osc 1 Detune", "cents", -100.0f, 100.0f, 0.0f, 0.0f, 1},
    {"osc1Level", "Osc 1 Level", "%", 0.0f, 100.0f, 60.0f, 0.0f, 0},
    {"osc2Waveform", "Osc 2 Waveform", "", 0.0f, 3.0f, 0.0f, 0.0f, 0, waveformNames, choice},
    {"osc2Octave", "Osc 2 Octave", "oct", -3.0f, 3.0f, 0.0f, 0.0f, 0, {}, continuous, true},
    {"osc2Detune", "Osc 2 Detune", "cents", -100.0f, 100.0f, 0.0f, 0.0f, 1},
    {"osc2Level", "Osc 2 Level", "%", 0.0f, 100.0f, 40.0f, 0.0f, 0},
    {"noiseLevel", "Noise Level", "%", 0.0f, 100.0f, 0.0f, 0.0f, 0},
    {"filterType", "Filter Type", "", 0.0f, 2.0f, 0.0f, 0.0f, 0, filterTypeNames, choice},
    {"filterCutoff", "Filter Cutoff", "Hz", 20.0f, 20000.0f, 3000.0f, 1000.0f, 1, {}, frequency},
    {"filterResonance", "Filter Resonance", "", 0.5f, 10.0f, 0.707f, 2.0f, 3},
    {"filterEnvAmount", "Filter Env Amount", "oct", -8.0f, 8.0f, 0.0f, 0.0f, 2},
    {"ampEnvAttack", "Amp Env Attack", "ms", 1.0f, maxEnvelopeMs, 5.0f, centreEnvelopeMs, 1},
    {"ampEnvDecay", "Amp Env Decay", "ms", 1.0f, maxEnvelopeMs, 250.0f, centreEnvelopeMs, 1},
    {"ampEnvSustain", "Amp Env Sustain", "%", 0.0f, 100.0f, 70.0f, 0.0f, 0},
    {"ampEnvRelease", "Amp Env Release", "ms", 1.0f, maxEnvelopeMs, 150.0f, centreEnvelopeMs, 1},
    {"filterEnvAttack", "Filter Env Attack", "ms", 1.0f, maxEnvelopeMs, 5.0f, centreEnvelopeMs, 1},
    {"filterEnvDecay", "Filter Env Decay", "ms", 1.0f, maxEnvelopeMs, 250.0f, centreEnvelopeMs, 1},
    {"filterEnvSustain", "Filter Env Sustain", "%", 0.0f, 100.0f, 30.0f, 0.0f, 0},
    {"filterEnvRelease", "Filter Env Release", "ms", 1.0f, maxEnvelopeMs, 150.0f, centreEnvelopeMs, 1},
}};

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

/** PolyBLAMP residual (the integral of the polyBLEP): rounds a corner where the slope rises by 2 per sample. */
double polyBlamp (double t, double dt) noexcept
{
    if (t < dt)
    {
        const auto x = 1.0 - t / dt;
        return x * x * x / 3.0;
    }
    if (t > 1.0 - dt)
    {
        const auto x = (t - 1.0) / dt + 1.0;
        return x * x * x / 3.0;
    }
    return 0.0;
}

/** One sample of a waveform at phase t (0..1) that advances by dt per sample (below 0.5). Peak 1. */
double waveformSample (SynthWaveform waveform, double t, double dt) noexcept
{
    const auto shifted = [t] (double offset) { return t + offset < 1.0 ? t + offset : t + offset - 1.0; };
    switch (waveform)
    {
    case SynthWaveform::sine:
        return std::sin (twoPi * t);
    case SynthWaveform::triangle:
    {
        // Rises from 0; crest at 1/4, trough at 3/4, slope 4 per cycle.
        const auto fromTrough = shifted (0.25);
        const auto fromCrest = shifted (0.75);
        return 1.0 - 4.0 * std::abs (fromTrough - 0.5) +
               4.0 * dt * (polyBlamp (fromTrough, dt) - polyBlamp (fromCrest, dt));
    }
    case SynthWaveform::saw:
        return 2.0 * t - 1.0 - polyBlep (t, dt);
    case SynthWaveform::square:
        return (t < 0.5 ? 1.0 : -1.0) + polyBlep (t, dt) - polyBlep (shifted (0.5), dt);
    }
    return 0.0;
}

/** The waveforms mixed by weight: during a cross-fade several, otherwise only the one with weight 1. */
double mixedWaveforms (const std::array<double, 4>& weights, double t, double dt) noexcept
{
    double sum = 0.0;
    for (std::size_t i = 0; i < weights.size(); ++i)
    {
        if (weights[i] >= 1.0)
            return waveformSample (static_cast<SynthWaveform> (i), t, dt);
        if (weights[i] > 0.0)
            sum += weights[i] * waveformSample (static_cast<SynthWaveform> (i), t, dt);
    }
    return sum;
}

/** White noise in -1..1 (xorshift32; the state is never 0). */
double nextNoise (std::uint32_t& state) noexcept
{
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return static_cast<double> (state) / 2147483648.0 - 1.0;
}

/** A different noise for each note (splitmix-like), so the notes of a chord do not add up in phase. */
std::uint32_t noiseSeed (std::uint64_t noteNumber) noexcept
{
    auto x = noteNumber * 0x9e3779b97f4a7c15ull;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ull;
    return static_cast<std::uint32_t> (x >> 32) | 1u;
}

double noteToHz (int note) noexcept
{
    return 440.0 * std::pow (2.0, (note - 69) / 12.0);
}

/** Values so small that only denormals are left to compute with. */
void flushTiny (double& state) noexcept
{
    if (std::abs (state) < 1.0e-20)
        state = 0.0;
}
} // namespace

const char* BuiltinSynthPlugin::xmlTypeName = "vibeSynth";

const juce::Identifier& BuiltinSynthPlugin::levelDbProperty()
{
    static const juce::Identifier id (synthSpecs[level].stateProperty);
    return id;
}

BuiltinSynthPlugin::BuiltinSynthPlugin (tracktion::PluginCreationInfo info)
    : BuiltinParameterPlugin (info, synthSpecs)
{
    displayName = getPluginName();
}

BuiltinSynthPlugin::~BuiltinSynthPlugin()
{
    notifyListenersOfDeletion();
}

double BuiltinSynthPlugin::getTailLength() const
{
    return static_cast<double> (value (ampEnvRelease)) / 1000.0;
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

//==============================================================================
void BuiltinSynthPlugin::Envelope::release() noexcept
{
    stage = Stage::release;
    releaseFrom = level;
}

bool BuiltinSynthPlugin::Envelope::advance (const EnvelopeTimes& times, double sustainLevel) noexcept
{
    switch (stage)
    {
    case Stage::idle:
        break;
    case Stage::attack:
        level += times.attackStep;
        if (level >= 1.0)
        {
            level = 1.0;
            stage = Stage::decay;
        }
        break;
    case Stage::decay:
        level -= times.decayStep;
        if (level <= sustainLevel)
        {
            level = sustainLevel;
            stage = Stage::sustain;
        }
        break;
    case Stage::sustain:
        level = sustainLevel; // a changed sustain level ramps
        break;
    case Stage::release:
        level -= releaseStep;
        if (level <= 0.0)
        {
            level = 0.0;
            stage = Stage::idle;
        }
        break;
    }
    return stage != Stage::idle;
}

//==============================================================================
template <typename Function>
void BuiltinSynthPlugin::Ramps::forEach (Frame& frame, Function&& function)
{
    for (std::size_t osc = 0; osc < numOscillators; ++osc)
    {
        for (std::size_t i = 0; i < numWaveforms; ++i)
            function (waveforms[osc][i], frame.waveforms[osc][i]);
        function (oscLevel[osc], frame.oscLevel[osc]);
    }
    for (std::size_t i = 0; i < numFilterTypes; ++i)
        function (filterTypes[i], frame.filterTypes[i]);
    function (noiseLevel, frame.noiseLevel);
    function (cutoffHz, frame.cutoffHz);
    function (k, frame.k);
    function (envAmount, frame.envAmount);
    function (ampSustain, frame.ampSustain);
    function (filterSustain, frame.filterSustain);
}

BuiltinSynthPlugin::Frame BuiltinSynthPlugin::targetFrame() const noexcept
{
    const auto fraction = [this] (std::size_t index) { return static_cast<double> (value (index)) / 100.0; };
    const auto select = [this] (std::size_t index, auto& weights)
    {
        const auto last = static_cast<int> (weights.size()) - 1;
        weights[static_cast<std::size_t> (std::clamp (static_cast<int> (std::lround (value (index))), 0, last))] = 1.0;
    };

    Frame frame;
    select (osc1Waveform, frame.waveforms[0]);
    select (osc2Waveform, frame.waveforms[1]);
    frame.oscLevel = {fraction (osc1Level), fraction (osc2Level)};
    frame.noiseLevel = fraction (noiseLevel);
    select (filterType, frame.filterTypes);
    frame.cutoffHz = std::max (minCutoffHz, static_cast<double> (value (filterCutoff)));
    // 1 / Q, written so that the default (shown as 0.707) is exactly a Butterworth filter.
    const auto butterworth = static_cast<double> (synthSpecs[filterResonance].defaultValue);
    frame.k = std::sqrt (2.0) * (butterworth / std::max (0.1, static_cast<double> (value (filterResonance))));
    frame.envAmount = static_cast<double> (value (filterEnvAmount));
    frame.ampSustain = fraction (ampEnvSustain);
    frame.filterSustain = fraction (filterEnvSustain);
    return frame;
}

BuiltinSynthPlugin::EnvelopeTimes BuiltinSynthPlugin::envelopeTimes (std::size_t attackIndex,
                                                                     double sustain) const noexcept
{
    // Attack, decay, sustain and release follow each other in the table.
    const auto samples = [this] (std::size_t index)
    { return std::max (1.0, static_cast<double> (value (index)) / 1000.0 * currentRate); };
    return {1.0 / samples (attackIndex), (1.0 - sustain) / samples (attackIndex + 1), samples (attackIndex + 3)};
}

bool BuiltinSynthPlugin::isDefaultSound() const noexcept
{
    for (std::size_t i = 0; i < numParameters; ++i)
        if (i != level && !juce::exactlyEqual (value (i), synthSpecs[i].defaultValue))
            return false;
    return true;
}

void BuiltinSynthPlugin::resetVoices() noexcept
{
    voices.fill (Voice{});
    stolenVoices.fill (Voice{});
    noteCounter = 0;
}

void BuiltinSynthPlugin::prepare (double newSampleRate) noexcept
{
    currentRate = newSampleRate > 0.0 ? newSampleRate : 44100.0;

    auto target = targetFrame();
    ramps.forEach (target,
                   [this] (auto& ramp, double targetValue)
                   {
                       ramp.reset (currentRate, smoothingSeconds);
                       ramp.setCurrentAndTargetValue (targetValue);
                   });
    framesConstant = false;

    levelGain.reset (currentRate, smoothingSeconds);
    levelGain.setCurrentAndTargetValue (juce::Decibels::decibelsToGain (value (level)));
}

void BuiltinSynthPlugin::readParameters() noexcept
{
    auto target = targetFrame();
    ramps.forEach (target,
                   [this] (auto& ramp, double targetValue)
                   {
                       ramp.setTargetValue (targetValue);
                       if (ramp.isSmoothing())
                           framesConstant = false;
                   });

    ampTimes = envelopeTimes (ampEnvAttack, target.ampSustain);
    filterTimes = envelopeTimes (filterEnvAttack, target.filterSustain);

    const auto ratio = [this] (std::size_t octaveIndex, std::size_t detuneIndex)
    {
        return std::pow (2.0, std::round (static_cast<double> (value (octaveIndex))) +
                                  static_cast<double> (value (detuneIndex)) / 1200.0);
    };
    pitchRatio = {ratio (osc1Octave, osc1Detune), ratio (osc2Octave, osc2Detune)};
}

void BuiltinSynthPlugin::nextFrames (int numFrames) noexcept
{
    if (framesConstant)
        return;

    bool smoothing = false;
    ramps.forEach (frames[0], [&smoothing] (auto& ramp, double&) { smoothing = smoothing || ramp.isSmoothing(); });
    if (!smoothing)
    {
        ramps.forEach (frames[0], [] (auto& ramp, double& frameValue) { frameValue = ramp.getTargetValue(); });
        std::fill (frames.begin() + 1, frames.end(), frames[0]);
        framesConstant = true;
        return;
    }
    for (int i = 0; i < numFrames; ++i)
        ramps.forEach (frames[static_cast<std::size_t> (i)],
                       [] (auto& ramp, double& frameValue) { frameValue = ramp.getNextValue(); });
}

//==============================================================================
void BuiltinSynthPlugin::startNote (int note, float velocity) noexcept
{
    // A free voice, else the oldest one (deterministic: by start order, ties impossible).
    auto* target = &voices.front();
    for (auto& voice : voices)
    {
        if (voice.amp.stage == Stage::idle)
        {
            target = &voice;
            break;
        }
        if (voice.startOrder < target->startOrder)
            target = &voice;
    }
    if (target->amp.stage != Stage::idle && !isDefaultSound())
        fadeOut (*target);

    Voice voice;
    voice.amp.stage = Stage::attack;
    voice.filterEnv.stage = Stage::attack;
    voice.note = note;
    voice.startOrder = ++noteCounter;
    voice.gain = maxVoiceGain * std::clamp (static_cast<double> (velocity), 0.0, 1.0);
    voice.frequency = noteToHz (note);
    voice.noise = noiseSeed (voice.startOrder);
    *target = voice;
}

void BuiltinSynthPlugin::fadeOut (const Voice& voice) noexcept
{
    // A free slot (stage idle has fade 1), else the quietest one.
    auto* slot = &stolenVoices.front();
    for (auto& candidate : stolenVoices)
    {
        if (candidate.amp.stage == Stage::idle)
        {
            slot = &candidate;
            break;
        }
        if (candidate.fade < slot->fade)
            slot = &candidate;
    }
    *slot = voice;
}

void BuiltinSynthPlugin::releaseNote (int note) noexcept
{
    for (auto& voice : voices)
    {
        if (voice.note == note && voice.amp.stage != Stage::idle && voice.amp.stage != Stage::release)
        {
            voice.amp.release();
            voice.filterEnv.release();
        }
    }
}

void BuiltinSynthPlugin::releaseAll() noexcept
{
    for (auto& voice : voices)
    {
        if (voice.amp.stage != Stage::idle && voice.amp.stage != Stage::release)
        {
            voice.amp.release();
            voice.filterEnv.release();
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

//==============================================================================
void BuiltinSynthPlugin::updateCutoff (Voice& voice, const Frame& frame) const noexcept
{
    voice.samplesToFilterUpdate = filterUpdateSamples;
    flushTiny (voice.ic1);
    flushTiny (voice.ic2);

    auto cutoff = frame.cutoffHz;
    if (!juce::exactlyEqual (frame.envAmount, 0.0))
        cutoff = std::max (minCutoffHz, cutoff * std::exp2 (frame.envAmount * voice.filterEnv.level));
    cutoff = std::min (cutoff, maxFrequencyRatio * currentRate);

    // End the previous ramp on its exact value.
    if (!juce::exactlyEqual (voice.gStep, 0.0))
    {
        voice.g = voice.gTarget;
        voice.gStep = 0.0;
        voice.coefficientsValid = false;
    }
    if (juce::exactlyEqual (cutoff, voice.cutoffHz))
        return;

    const auto first = voice.cutoffHz <= 0.0;
    voice.cutoffHz = cutoff;
    voice.gTarget = std::tan (pi * cutoff / currentRate);
    if (first)
        voice.g = voice.gTarget;
    else
        voice.gStep = (voice.gTarget - voice.g) / filterUpdateSamples;
}

double BuiltinSynthPlugin::nextFilterSample (Voice& voice, const Frame& frame, double input) const noexcept
{
    if (--voice.samplesToFilterUpdate < 0)
    {
        updateCutoff (voice, frame);
        --voice.samplesToFilterUpdate;
    }

    // Topology-preserving-transform state-variable filter (Zavalishin / Simper), stable for every g, k > 0.
    if (!voice.coefficientsValid || !juce::exactlyEqual (voice.gStep, 0.0) || !juce::exactlyEqual (voice.k, frame.k))
    {
        voice.g += voice.gStep;
        voice.k = frame.k;
        voice.a1 = 1.0 / (1.0 + voice.g * (voice.g + voice.k));
        voice.a2 = voice.g * voice.a1;
        voice.a3 = voice.g * voice.a2;
        voice.coefficientsValid = true;
    }
    const auto v3 = input - voice.ic2;
    const auto v1 = voice.a1 * voice.ic1 + voice.a2 * v3;
    const auto v2 = voice.ic2 + voice.a2 * voice.ic1 + voice.a3 * v3;
    voice.ic1 = 2.0 * v1 - voice.ic1;
    voice.ic2 = 2.0 * v2 - voice.ic2;

    const auto [lowPass, highPass, bandPass] = frame.filterTypes;
    if (lowPass >= 1.0)
        return v2;
    return lowPass * v2 + highPass * (input - voice.k * v1 - v2) + bandPass * voice.k * v1;
}

double BuiltinSynthPlugin::nextSample (Voice& voice, const Frame& frame) const noexcept
{
    if (!voice.amp.advance (ampTimes, frame.ampSustain))
    {
        voice = Voice{};
        return 0.0;
    }
    voice.filterEnv.advance (filterTimes, frame.filterSustain);

    double source = 0.0;
    for (std::size_t osc = 0; osc < numOscillators; ++osc)
    {
        auto& phase = voice.phase[osc];
        const auto increment = voice.phaseIncrement[osc];
        if (frame.oscLevel[osc] > 0.0)
            source += frame.oscLevel[osc] * mixedWaveforms (frame.waveforms[osc], phase, increment);
        phase += increment;
        if (phase >= 1.0)
            phase -= 1.0;
    }
    if (frame.noiseLevel > 0.0)
        source += frame.noiseLevel * nextNoise (voice.noise);

    return nextFilterSample (voice, frame, source) * voice.gain * voice.amp.level;
}

void BuiltinSynthPlugin::render (juce::AudioBuffer<float>& buffer, int startSample, int numSamples) noexcept
{
    const auto numChannels = std::min (buffer.getNumChannels(), 2);
    if (numSamples <= 0 || numChannels == 0)
        return;

    const auto prepareVoice = [this] (Voice& voice)
    {
        for (std::size_t osc = 0; osc < numOscillators; ++osc)
            voice.phaseIncrement[osc] =
                std::min (voice.frequency * pitchRatio[osc], maxFrequencyRatio * currentRate) / currentRate;
        voice.amp.releaseStep = voice.amp.releaseFrom / ampTimes.releaseSamples;
        voice.filterEnv.releaseStep = voice.filterEnv.releaseFrom / filterTimes.releaseSamples;
    };
    for (auto& voice : voices)
        if (voice.amp.stage != Stage::idle)
            prepareVoice (voice);
    for (auto& voice : stolenVoices)
        if (voice.amp.stage != Stage::idle)
            prepareVoice (voice);
    const auto fadeStep = 1.0 / std::max (1.0, stealFadeSeconds * currentRate);

    for (int done = 0; done < numSamples;)
    {
        const auto count = std::min (maxFrames, numSamples - done);
        nextFrames (count);
        auto* left = buffer.getWritePointer (0, startSample + done);
        auto* right = numChannels > 1 ? buffer.getWritePointer (1, startSample + done) : nullptr;
        const auto add = [left, right] (int i, double sample)
        {
            const auto value = static_cast<float> (sample);
            left[i] += value;
            if (right != nullptr)
                right[i] += value;
        };

        for (auto& voice : voices)
            for (int i = 0; i < count && voice.amp.stage != Stage::idle; ++i)
                add (i, nextSample (voice, frames[static_cast<std::size_t> (i)]));

        for (auto& voice : stolenVoices)
        {
            for (int i = 0; i < count && voice.amp.stage != Stage::idle; ++i)
            {
                voice.fade -= fadeStep;
                if (voice.fade <= 0.0)
                    voice = Voice{};
                else
                    add (i, voice.fade * nextSample (voice, frames[static_cast<std::size_t> (i)]));
            }
        }
        done += count;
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
    readParameters();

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
    const auto target = juce::Decibels::decibelsToGain (value (level));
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
