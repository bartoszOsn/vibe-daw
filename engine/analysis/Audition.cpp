#include "vibe/analysis/Audition.h"

#include "vibe/audio/BuiltinDrumSynth.h"
#include "vibe/model/Clips.h"
#include "vibe/model/Devices.h"
#include "vibe/model/Master.h"
#include "vibe/model/Tracks.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <stdexcept>

namespace vibe::analysis
{
namespace
{
schema::NoteInput note (int pitch, double start, double length, int velocity)
{
    schema::NoteInput n;
    n.pitch = pitch;
    n.start = start;
    n.length = length;
    n.velocity = velocity;
    return n;
}

constexpr double twoPi = 2.0 * std::numbers::pi;

/** Adds the kick- and snare-like transients (identical on both channels). */
void addTransients (juce::AudioBuffer<float>& out, double sampleRate)
{
    const auto beatSamples = static_cast<int> (std::llround (AuditionEdit::beatsToSeconds (1.0) * sampleRate));
    const auto total = out.getNumSamples();
    juce::Random noise (0x5eed'0001);

    for (int beat = 0; beat * beatSamples < total; ++beat)
    {
        const auto begin = beat * beatSamples;
        const auto end = std::min (total, begin + beatSamples);
        const bool snare = beat % 2 == 1; // beats 2 and 4 of each bar
        double kickPhase = 0.0;
        double bodyPhase = 0.0;
        for (int i = begin; i < end; ++i)
        {
            const auto t = static_cast<double> (i - begin) / sampleRate;
            const auto kickFrequency = 45.0 + 75.0 * std::exp (-t / 0.03);
            kickPhase += twoPi * kickFrequency / sampleRate;
            auto sample = 0.35 * std::exp (-t / 0.12) * std::sin (kickPhase);
            if (snare)
            {
                bodyPhase += twoPi * 190.0 / sampleRate;
                sample += 0.2 * std::exp (-t / 0.06) * (2.0 * noise.nextDouble() - 1.0);
                sample += 0.1 * std::exp (-t / 0.08) * std::sin (bodyPhase);
            }
            for (int ch = 0; ch < out.getNumChannels(); ++ch)
                out.addSample (ch, i, static_cast<float> (sample));
        }
    }
}

/** Gain of the 5 ms fade in/out of the continuous parts at sample i of n. */
double edgeFade (int i, int n, double sampleRate)
{
    const auto fade = std::max (1.0, 0.005 * sampleRate);
    return std::min ({1.0, (i + 0.5) / fade, (n - i - 0.5) / fade});
}

/** Adds pink noise (Paul Kellet's refined filter on white noise) at targetRms, independent per channel. */
void addPinkNoise (juce::AudioBuffer<float>& out, double sampleRate, double targetRms)
{
    const auto n = out.getNumSamples();
    std::vector<double> pink (static_cast<std::size_t> (n));
    for (int ch = 0; ch < out.getNumChannels(); ++ch)
    {
        juce::Random white (0x5eed'0100 + ch);
        std::array<double, 7> b{};
        double sumSquares = 0.0;
        for (int i = 0; i < n; ++i)
        {
            const auto w = 2.0 * white.nextDouble() - 1.0;
            b[0] = 0.99886 * b[0] + w * 0.0555179;
            b[1] = 0.99332 * b[1] + w * 0.0750759;
            b[2] = 0.96900 * b[2] + w * 0.1538520;
            b[3] = 0.86650 * b[3] + w * 0.3104856;
            b[4] = 0.55000 * b[4] + w * 0.5329522;
            b[5] = -0.7616 * b[5] - w * 0.0168980;
            const auto value = b[0] + b[1] + b[2] + b[3] + b[4] + b[5] + b[6] + w * 0.5362;
            b[6] = w * 0.115926;
            pink[static_cast<std::size_t> (i)] = value;
            sumSquares += value * value;
        }
        const auto gain = sumSquares > 0.0 ? targetRms / std::sqrt (sumSquares / n) : 0.0;
        for (int i = 0; i < n; ++i)
            out.addSample (
                ch, i, static_cast<float> (gain * pink[static_cast<std::size_t> (i)] * edgeFade (i, n, sampleRate)));
    }
}

/** Adds the sustained sine chord (identical on both channels). */
void addChord (juce::AudioBuffer<float>& out, double sampleRate)
{
    constexpr std::array<double, 3> frequencies{130.81, 196.00, 329.63};
    constexpr double amplitude = 0.05;
    const auto n = out.getNumSamples();
    for (int i = 0; i < n; ++i)
    {
        double sample = 0.0;
        for (const auto f : frequencies)
            sample += amplitude * std::sin (twoPi * f * i / sampleRate);
        sample *= edgeFade (i, n, sampleRate);
        for (int ch = 0; ch < out.getNumChannels(); ++ch)
            out.addSample (ch, i, static_cast<float> (sample));
    }
}
} // namespace

const std::vector<schema::NoteInput>& auditionReferencePhrase()
{
    static const std::vector<schema::NoteInput> phrase{
        // Bar 1: bass note under a C major chord.
        note (36, 0.0, 4.0, 100),
        note (60, 0.0, 4.0, 80),
        note (64, 0.0, 4.0, 80),
        note (67, 0.0, 4.0, 80),
        // Bar 2: bass note under a short melody.
        note (41, 4.0, 4.0, 100),
        note (69, 4.0, 0.9, 96),
        note (72, 5.0, 0.9, 96),
        note (69, 6.0, 0.9, 96),
        note (67, 7.0, 0.9, 96),
    };
    return phrase;
}

const std::vector<schema::NoteInput>& auditionDrumPattern()
{
    using audio::Drum;
    static const auto pattern = []
    {
        std::vector<schema::NoteInput> notes;
        const auto hit = [&notes] (Drum drum, double beat, int velocity)
        {
            notes.push_back (
                note (audio::drumNotes[static_cast<std::size_t> (drum)], auditionDrumRestBeats + beat, 0.5, velocity));
        };
        for (int eighth = 0; eighth < 12; ++eighth) // up to the fill; an open hat on the "and" of beat 4
            if (eighth != 7)
                hit (Drum::closedHat, 0.5 * eighth, eighth % 2 == 0 ? 95 : 75);
        hit (Drum::openHat, 3.5, 100);
        hit (Drum::cymbal, 0.0, 100);
        // Bar 1.
        hit (Drum::kick, 0.0, 120);
        hit (Drum::snare, 1.0, 115);
        hit (Drum::kick, 1.5, 95);
        hit (Drum::kick, 2.5, 110);
        hit (Drum::snare, 3.0, 115);
        // Bar 2.
        hit (Drum::kick, 4.0, 120);
        hit (Drum::clap, 5.0, 115);
        hit (Drum::kick, 5.5, 95);
        hit (Drum::highTom, 6.0, 105);
        hit (Drum::kick, 6.5, 110);
        hit (Drum::lowTom, 7.0, 110);
        hit (Drum::lowTom, 7.5, 90);
        return notes;
    }();
    return pattern;
}

const std::vector<schema::NoteInput>& auditionNotesFor (std::string_view pluginId)
{
    return pluginId == model::drumSynthPluginId ? auditionDrumPattern() : auditionReferencePhrase();
}

double phraseEndBeats (const std::vector<schema::NoteInput>& notes)
{
    double end = 0.0;
    for (const auto& n : notes)
        end = std::max (end, n.start + n.length);
    return end;
}

juce::AudioBuffer<float> auditionReferenceSignal (double sampleRate)
{
    const auto length = static_cast<int> (std::llround (auditionReferenceSignalSeconds * sampleRate));
    juce::AudioBuffer<float> out (2, std::max (0, length));
    out.clear();
    if (length <= 0)
        return out;
    addTransients (out, sampleRate);
    addPinkNoise (out, sampleRate, 0.0316); // about -30 dBFS RMS
    addChord (out, sampleRate);
    return out;
}

AuditionEdit::ScratchFile::~ScratchFile()
{
    if (file != juce::File{})
        file.deleteFile();
}

AuditionEdit::AuditionEdit (tracktion::Engine& engine, schema::TrackKind kind, const juce::File& scratchFolder)
    : scratch (scratchFolder)
{
    JUCE_ASSERT_MESSAGE_THREAD

    const auto id = tracktion::ProjectItemID::createNewID (0);
    tracktion::Edit::Options options{engine, tracktion::loadEditFromFile (engine, {}, id), id};
    options.role = tracktion::Edit::forRendering;
    options.numAudioTracks = 0;
    options.defaultMasterVolumedB = model::newProjectMasterVolumeDb;
    temporary = tracktion::Edit::createEdit (std::move (options));
    if (temporary == nullptr)
        throw std::runtime_error ("Cannot create the audition edit");

    auto& tempo = temporary->tempoSequence;
    tempo.getTempo (0)->state.setProperty (tracktion::IDs::bpm, auditionTempoBpm, nullptr);
    auto* timeSig = tempo.getTimeSig (0);
    timeSig->numerator = 4;
    timeSig->denominator = 4;
    tempo.updateTempoData();

    auditionTrack = model::insertTrack (*temporary, kind, "Audition", 0);
}

AuditionEdit::~AuditionEdit()
{
    auditionTrack = nullptr;
    temporary.reset();
}

void AuditionEdit::addDevice (const tracktion::Plugin::Ptr& plugin)
{
    model::insertDevice (*auditionTrack, plugin, 0);
}

void AuditionEdit::setPhrase (const std::vector<schema::NoteInput>& notes)
{
    const auto clip = model::insertMidiClip (*auditionTrack, "Phrase", model::BeatSpan{0.0, phraseEndBeats (notes)});
    if (clip == nullptr)
        throw std::runtime_error ("Cannot create the audition phrase clip");
    model::addNotes (*clip, notes);
}

bool AuditionEdit::setAudio (const juce::AudioBuffer<float>& audio, double sampleRate)
{
    if (!scratch.isDirectory() && !scratch.createDirectory().wasOk())
        return false;
    audioFile.file = scratch.getChildFile ("vibe-audition-" + juce::Uuid().toString() + ".wav");

    {
        juce::WavAudioFormat wav;
        std::unique_ptr<juce::FileOutputStream> stream (audioFile.file.createOutputStream());
        if (stream == nullptr)
            return false;
        // 32-bit IEEE float: the reference signal reaches the plugin unchanged.
        const std::unique_ptr<juce::AudioFormatWriter> writer (wav.createWriterFor (
            stream.get(), sampleRate, static_cast<unsigned int> (audio.getNumChannels()), 32, {}, 0));
        if (writer == nullptr)
            return false;
        juce::ignoreUnused (stream.release()); // owned by the writer now
        if (!writer->writeFromAudioSampleBuffer (audio, 0, audio.getNumSamples()))
            return false;
    }

    const auto length = tracktion::TimeDuration::fromSeconds (audio.getNumSamples() / sampleRate);
    const tracktion::ClipPosition position{{tracktion::TimePosition(), length}, {}};
    return tracktion::insertWaveClip (*auditionTrack, "Reference", audioFile.file, position,
                                      tracktion::DeleteExistingClips::no) != nullptr;
}

AnalysisRenderResult AuditionEdit::render (double lengthSeconds, const AnalysisRenderOptions& options,
                                           const TaskControl& control)
{
    const tracktion::TimeRange range (tracktion::TimePosition(), tracktion::TimeDuration::fromSeconds (lengthSeconds));
    return renderEditForAnalysis (offlineRender, *temporary, range, options, false, control);
}
} // namespace vibe::analysis
