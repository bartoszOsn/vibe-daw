#include "vibe/audio/BuiltinDrumSynth.h"

#include "SynthDsp.h"
#include "vibe/audio/TrackFader.h"

#include <algorithm>
#include <cmath>
#include <type_traits>

namespace vibe::audio
{
namespace
{
using P = BuiltinDrumSynthPlugin;

constexpr ParameterSpec pitch (const char* id, const char* name, float low, float high, float value, float centre)
{
    return {id, name, "Hz", low, high, value, centre, 1, {}, schema::ParameterType::frequency};
}
constexpr ParameterSpec time (const char* id, const char* name, float low, float high, float value, float centre)
{
    return {id, name, "ms", low, high, value, centre, 1};
}
constexpr ParameterSpec semitones (const char* id, const char* name, float low, float high, float value)
{
    return {id, name, "st", low, high, value, 0.0f, 1};
}
constexpr ParameterSpec percent (const char* id, const char* name, float value)
{
    return {id, name, "%", 0.0f, 100.0f, value, 0.0f, 0};
}
constexpr ParameterSpec volume (const char* id, const char* name)
{
    return {id, name, "dB", -60.0f, 6.0f, 0.0f, 0.0f, 1};
}
constexpr ParameterSpec pan (const char* id, const char* name)
{
    return {id, name, "%", -100.0f, 100.0f, 0.0f, 0.0f, 0};
}

// In the order of BuiltinDrumSynthPlugin::Parameter. The defaults are the sound of a new device; projects store every
// value.
constexpr std::array<ParameterSpec, P::numParameters> drumSpecs{{
    pitch ("kickTune", "Kick Tune", 30, 120, 50, 60),
    semitones ("kickSweep", "Kick Sweep", 0, 48, 24),
    time ("kickPitchDecay", "Kick Pitch Decay", 5, 500, 120, 100),
    time ("kickDecay", "Kick Decay", 50, 3000, 550, 500),
    percent ("kickAttack", "Kick Attack", 35),
    percent ("kickDrive", "Kick Drive", 40),
    volume ("kickVolume", "Kick Volume"),
    pan ("kickPan", "Kick Pan"),
    pitch ("snareTune", "Snare Tune", 100, 400, 185, 200),
    time ("snareToneDecay", "Snare Tone Decay", 20, 1000, 180, 200),
    percent ("snareNoise", "Snare Noise", 60),
    time ("snareDecay", "Snare Decay", 30, 2000, 280, 300),
    pitch ("snareBrightness", "Snare Brightness", 1000, 16000, 9000, 5000),
    volume ("snareVolume", "Snare Volume"),
    pan ("snarePan", "Snare Pan"),
    pitch ("clapTone", "Clap Tone", 500, 4000, 1300, 1500),
    time ("clapSpread", "Clap Spread", 4, 30, 10, 0),
    time ("clapDecay", "Clap Decay", 30, 2000, 280, 300),
    volume ("clapVolume", "Clap Volume"),
    pan ("clapPan", "Clap Pan"),
    semitones ("closedHatTune", "Closed Hat Tune", -24, 24, 0),
    time ("closedHatDecay", "Closed Hat Decay", 10, 1000, 80, 150),
    pitch ("closedHatTone", "Closed Hat Tone", 3000, 12000, 7500, 6000),
    percent ("closedHatMetal", "Closed Hat Metal", 60),
    volume ("closedHatVolume", "Closed Hat Volume"),
    pan ("closedHatPan", "Closed Hat Pan"),
    semitones ("openHatTune", "Open Hat Tune", -24, 24, 0),
    time ("openHatDecay", "Open Hat Decay", 50, 3000, 600, 500),
    pitch ("openHatTone", "Open Hat Tone", 3000, 12000, 7000, 6000),
    percent ("openHatMetal", "Open Hat Metal", 60),
    volume ("openHatVolume", "Open Hat Volume"),
    pan ("openHatPan", "Open Hat Pan"),
    pitch ("lowTomTune", "Low Tom Tune", 50, 400, 90, 150),
    semitones ("lowTomSweep", "Low Tom Sweep", 0, 24, 6),
    time ("lowTomDecay", "Low Tom Decay", 50, 3000, 600, 500),
    percent ("lowTomAttack", "Low Tom Attack", 30),
    volume ("lowTomVolume", "Low Tom Volume"),
    pan ("lowTomPan", "Low Tom Pan"),
    pitch ("highTomTune", "High Tom Tune", 50, 400, 165, 150),
    semitones ("highTomSweep", "High Tom Sweep", 0, 24, 6),
    time ("highTomDecay", "High Tom Decay", 50, 3000, 450, 500),
    percent ("highTomAttack", "High Tom Attack", 30),
    volume ("highTomVolume", "High Tom Volume"),
    pan ("highTomPan", "High Tom Pan"),
    semitones ("cymbalTune", "Cymbal Tune", -24, 24, 0),
    time ("cymbalDecay", "Cymbal Decay", 200, 6000, 2500, 2000),
    pitch ("cymbalTone", "Cymbal Tone", 1500, 10000, 3500, 4000),
    percent ("cymbalMetal", "Cymbal Metal", 50),
    volume ("cymbalVolume", "Cymbal Volume"),
    pan ("cymbalPan", "Cymbal Pan"),
}};

/** The volume of each drum; its pan follows. */
constexpr std::array<std::size_t, numDrums> volumeIndex{P::kickVolume,      P::snareVolume,   P::clapVolume,
                                                        P::closedHatVolume, P::openHatVolume, P::lowTomVolume,
                                                        P::highTomVolume,   P::cymbalVolume};

/** The parameters that decide how long the drums sound. */
constexpr std::array<std::size_t, 9> decayIndex{P::kickDecay,   P::snareToneDecay, P::snareDecay,
                                                P::clapDecay,   P::closedHatDecay, P::openHatDecay,
                                                P::lowTomDecay, P::highTomDecay,   P::cymbalDecay};

/** The noise of a drum's hit: another one for every hit and drum. */
std::uint32_t hitSeed (std::size_t drum, std::uint64_t hitNumber) noexcept
{
    return noiseSeed (hitNumber * numDrums + drum + 1);
}
} // namespace

const char* BuiltinDrumSynthPlugin::xmlTypeName = "vibeDrumSynth";

BuiltinDrumSynthPlugin::BuiltinDrumSynthPlugin (tracktion::PluginCreationInfo info)
    : BuiltinParameterPlugin (info, drumSpecs)
{
    displayName = getPluginName();
}

BuiltinDrumSynthPlugin::~BuiltinDrumSynthPlugin()
{
    notifyListenersOfDeletion();
}

double BuiltinDrumSynthPlugin::getTailLength() const
{
    float longest = 0.0f;
    for (const auto index : decayIndex)
        longest = std::max (longest, value (index));
    // The last clap starts after three spreads.
    longest = std::max (longest, value (clapDecay) + 3.0f * value (clapSpread));
    return static_cast<double> (longest) / 1000.0;
}

void BuiltinDrumSynthPlugin::initialise (const tracktion::PluginInitialisationInfo& info)
{
    requestedSampleRate.store (info.sampleRate);
    resetRequested.store (true);
}

void BuiltinDrumSynthPlugin::deinitialise()
{
    resetRequested.store (true);
}

void BuiltinDrumSynthPlugin::reset()
{
    resetRequested.store (true);
}

void BuiltinDrumSynthPlugin::midiPanic()
{
    resetRequested.store (true);
}

void BuiltinDrumSynthPlugin::watchHits (bool watch) noexcept
{
    if (hitsWatched.exchange (watch) != watch)
        (void)takeHits();
}

BuiltinDrumSynthPlugin::Hits BuiltinDrumSynthPlugin::takeHits() noexcept
{
    Hits hits{};
    for (std::size_t i = 0; i < numDrums; ++i)
        hits[i] = strongestHits[i].exchange (0.0f);
    return hits;
}

void BuiltinDrumSynthPlugin::noteHit (std::size_t drum, float velocity) noexcept
{
    auto noted = strongestHits[drum].load();
    while (noted < velocity && !strongestHits[drum].compare_exchange_weak (noted, velocity))
    {
    }
}

//==============================================================================
template <typename ValueOf>
DrumVoice BuiltinDrumSynthPlugin::makeVoice (Drum drum, const DrumHit& hit, ValueOf&& valueOf) noexcept
{
    const auto plain = [&valueOf] (std::size_t index) { return static_cast<double> (valueOf (index)); };
    const auto share = [&plain] (std::size_t index) { return std::clamp (plain (index) / 100.0, 0.0, 1.0); };
    // Tune, Decay, Tone and Metal, and Tune, Sweep, Decay and Attack, follow each other in the table.
    const auto metal = [&] (std::size_t first)
    { return MetalSettings{plain (first), plain (first + 1), plain (first + 2), share (first + 3)}; };
    const auto tom = [&] (std::size_t first, bool inverted)
    { return TomSettings{plain (first), plain (first + 1), plain (first + 2), share (first + 3), inverted}; };

    switch (drum)
    {
    case Drum::kick:
        return KickVoice ({plain (kickTune), plain (kickSweep), plain (kickPitchDecay), plain (kickDecay),
                           share (kickAttack), share (kickDrive)},
                          hit);
    case Drum::snare:
        return SnareVoice ({plain (snareTune), plain (snareToneDecay), share (snareNoise), plain (snareDecay),
                            plain (snareBrightness)},
                           hit);
    case Drum::clap:
        return ClapVoice ({plain (clapTone), plain (clapSpread), plain (clapDecay)}, hit);
    case Drum::closedHat:
        return HatVoice (metal (closedHatTune), hit);
    case Drum::openHat:
        return HatVoice (metal (openHatTune), hit);
    case Drum::lowTom:
        return TomVoice (tom (lowTomTune, true), hit);
    case Drum::highTom:
        return TomVoice (tom (highTomTune, false), hit);
    case Drum::cymbal:
        return CymbalVoice (metal (cymbalTune), hit);
    }
    return {};
}

BuiltinDrumSynthPlugin::Values BuiltinDrumSynthPlugin::setValues() const
{
    Values values{};
    for (std::size_t i = 0; i < values.size(); ++i)
        values[i] = parameter (i).getCurrentExplicitValue();
    return values;
}

std::vector<float> BuiltinDrumSynthPlugin::renderHit (Drum drum, const Values& values)
{
    const auto index = static_cast<std::size_t> (drum);
    auto voice = makeVoice (drum, {1.0, hitSeed (index, 1), renderHitSampleRate},
                            [&values] (std::size_t i) { return values[i]; });
    const auto gain = juce::Decibels::decibelsToGain (static_cast<double> (values[volumeIndex[index]]));

    std::vector<float> samples;
    std::visit (
        [&samples, gain] (auto& sound)
        {
            if constexpr (!std::is_same_v<std::decay_t<decltype (sound)>, std::monostate>)
                while (!sound.finished())
                    samples.push_back (static_cast<float> (gain * sound.next()));
        },
        voice);
    return samples;
}

//==============================================================================
void BuiltinDrumSynthPlugin::prepare (double newSampleRate) noexcept
{
    currentRate = newSampleRate > 0.0 ? newSampleRate : 44100.0;
    for (auto& channel : channels)
    {
        channel.hits.fill (Hit{});
        channel.hitCounter = 0;
        channel.left.reset (currentRate, smoothingSeconds);
        channel.right.reset (currentRate, smoothingSeconds);
    }
    readLevels (false);
}

void BuiltinDrumSynthPlugin::readLevels (bool ramp) noexcept
{
    for (std::size_t i = 0; i < numDrums; ++i)
    {
        const auto gains = TrackFaderPlugin::gainsFor (value (volumeIndex[i]), value (volumeIndex[i] + 1) / 100.0f);
        auto& [hits, hitCounter, left, right] = channels[i];
        if (ramp)
        {
            left.setTargetValue (gains.left);
            right.setTargetValue (gains.right);
        }
        else
        {
            left.setCurrentAndTargetValue (gains.left);
            right.setCurrentAndTargetValue (gains.right);
        }
    }
}

void BuiltinDrumSynthPlugin::fadeOut (Channel& channel) noexcept
{
    for (auto& hit : channel.hits)
    {
        if (hit.started)
            hit.fading = true;
        else
            hit = Hit{}; // hit and replaced at the same moment: it never sounds
    }
}

void BuiltinDrumSynthPlugin::fadeOutAll() noexcept
{
    for (auto& channel : channels)
        fadeOut (channel);
}

void BuiltinDrumSynthPlugin::startDrum (std::size_t drum, float velocity) noexcept
{
    auto& channel = channels[drum];
    fadeOut (channel);
    if (drum == static_cast<std::size_t> (Drum::closedHat))
        fadeOut (channels[static_cast<std::size_t> (Drum::openHat)]);

    // A free slot, else the one that has faded most.
    auto* target = &channel.hits.front();
    for (auto& hit : channel.hits)
    {
        if (std::holds_alternative<std::monostate> (hit.voice))
        {
            target = &hit;
            break;
        }
        if (hit.fade < target->fade)
            target = &hit;
    }

    const DrumHit hit{std::clamp (static_cast<double> (velocity), 0.0, 1.0), hitSeed (drum, ++channel.hitCounter),
                      currentRate};
    *target = Hit{};
    target->voice = makeVoice (static_cast<Drum> (drum), hit, [this] (std::size_t index) { return value (index); });
}

void BuiltinDrumSynthPlugin::handleMidi (const juce::MidiMessage& message, bool live) noexcept
{
    if (message.isAllSoundOff())
    {
        fadeOutAll();
    }
    else if (message.isNoteOn())
    {
        const auto key = std::find (drumNotes.begin(), drumNotes.end(), message.getNoteNumber());
        if (key == drumNotes.end())
            return;
        const auto drum = static_cast<std::size_t> (key - drumNotes.begin());
        startDrum (drum, message.getFloatVelocity());
        if (live)
            noteHit (drum, message.getFloatVelocity());
    }
}

//==============================================================================
void BuiltinDrumSynthPlugin::addHit (Hit& hit, double* output, int numSamples) const noexcept
{
    const auto fadeStep = 1.0 / std::max (1.0, fadeSeconds * currentRate);
    const auto ended = std::visit (
        [&hit, output, numSamples, fadeStep] (auto& sound)
        {
            if constexpr (std::is_same_v<std::decay_t<decltype (sound)>, std::monostate>)
            {
                return false;
            }
            else
            {
                hit.started = true;
                for (int i = 0; i < numSamples; ++i)
                {
                    if (hit.fading)
                        hit.fade -= fadeStep;
                    if (hit.fade <= 0.0 || sound.finished())
                        return true;
                    output[i] += hit.fade * sound.next();
                }
                return sound.finished();
            }
        },
        hit.voice);
    if (ended)
        hit = Hit{};
}

void BuiltinDrumSynthPlugin::render (juce::AudioBuffer<float>& buffer, int startSample, int numSamples) noexcept
{
    const auto numChannels = std::min (buffer.getNumChannels(), 2);
    if (numChannels == 0)
        return;

    for (int done = 0; done < numSamples;)
    {
        const auto count = std::min (maxFrames, numSamples - done);
        auto* leftOut = buffer.getWritePointer (0, startSample + done);
        auto* rightOut = numChannels > 1 ? buffer.getWritePointer (1, startSample + done) : nullptr;
        for (auto& [hits, hitCounter, left, right] : channels)
        {
            const auto sounding = std::any_of (hits.begin(), hits.end(), [] (const Hit& hit)
                                               { return !std::holds_alternative<std::monostate> (hit.voice); });
            if (!sounding)
            {
                left.skip (count);
                right.skip (count);
                continue;
            }
            std::array<double, maxFrames> mono{};
            for (auto& hit : hits)
                addHit (hit, mono.data(), count);
            for (int i = 0; i < count; ++i)
            {
                const auto sample = static_cast<float> (mono[static_cast<std::size_t> (i)]);
                const auto l = sample * left.getNextValue();
                const auto r = sample * right.getNextValue();
                if (rightOut != nullptr)
                {
                    leftOut[i] += l;
                    rightOut[i] += r;
                }
                else
                {
                    leftOut[i] += 0.5f * (l + r);
                }
            }
        }
        done += count;
    }
}

void BuiltinDrumSynthPlugin::applyToBuffer (const tracktion::PluginRenderContext& context)
{
    if (context.destBuffer == nullptr || context.bufferNumSamples <= 0)
        return;

    SCOPED_REALTIME_CHECK

    const auto skipped = blocksSkipped (context);
    if (resetRequested.exchange (false) || skipped)
        prepare (requestedSampleRate.load());
    readLevels (true);

    auto& buffer = *context.destBuffer;
    const auto start = context.bufferStartSample;
    const auto numSamples = context.bufferNumSamples;

    // An instrument replaces whatever audio reaches it.
    for (int channel = 0; channel < buffer.getNumChannels(); ++channel)
        buffer.clear (channel, start, numSamples);

    // Tracktion asks for all notes off after a seek or a start of playback, where the drums ring on, and in the last
    // block before a mute, where they fade. (Not when a loop starts again.) The time and the play state tell them
    // apart.
    const auto jumped = std::abs (context.editTime.getStart().inSeconds() - nextBlockTime) * currentRate > 0.5;
    const auto started = context.isPlaying && !wasPlaying;
    nextBlockTime = context.editTime.getEnd().inSeconds();
    wasPlaying = context.isPlaying;

    // T-169: live playback only, as the level meters.
    const auto live = hitsWatched.load() && !context.isRendering;

    int done = 0;
    if (auto* midi = context.bufferForMidiMessages)
    {
        if (midi->isAllNotesOff && !jumped && !started)
            fadeOutAll();

        for (const auto& message : *midi)
        {
            // Timestamps are seconds relative to the start of this block.
            const auto seconds = message.getTimeStamp() + context.midiBufferOffset;
            const auto at = std::clamp (static_cast<int> (std::llround (seconds * currentRate)), done, numSamples);
            render (buffer, start + done, at - done);
            done = at;
            handleMidi (message, live);
        }
    }
    render (buffer, start + done, numSamples - done);
}
} // namespace vibe::audio
