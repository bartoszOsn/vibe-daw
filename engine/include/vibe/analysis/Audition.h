#pragma once

#include "vibe/analysis/AnalysisRender.h"
#include "vibe/analysis/OfflineRender.h"
#include "vibe/schema/Commands.h"

#include <juce_audio_basics/juce_audio_basics.h>
#include <tracktion_engine/tracktion_engine.h>

#include <cstddef>
#include <memory>
#include <string_view>
#include <vector>

namespace vibe::analysis
{
/**
    Plugin and preset audition (T-065, analysis.audition): a single device played alone in a temporary Edit that
    belongs to no project, so the open project, its undo history and its playback are never touched.

    - Instruments play a MIDI phrase: the caller's notes or the built-in ones (auditionNotesFor()):
      auditionReferencePhrase(), for the drum synth auditionDrumPattern().
    - Effects process auditionReferenceSignal() from an audio clip.
    - The Edit runs at auditionTempoBpm in 4/4; the render covers the phrase or signal plus auditionTailSeconds, without
      the master chain (the track fader is at 0 dB, centre pan: unity).
*/

/** Tempo of the audition Edit; phrases are written in beats at this tempo. */
inline constexpr double auditionTempoBpm = 120.0;

/** Sample rate of every audition render (as analysis.analyze, T-063). */
inline constexpr double auditionSampleRate = 48000.0;

/** Rendered (and measured) after the phrase or signal, for release, delay and reverb tails. */
inline constexpr double auditionTailSeconds = 2.0;

/** Length of the reference signal: 2 bars of 4/4 at auditionTempoBpm. */
inline constexpr double auditionReferenceSignalSeconds = 4.0;

/** Limits of a caller's phrase: every note ends by this beat (32 s at 120 BPM); at most this many notes. */
inline constexpr double auditionMaxPhraseBeats = 64.0;
inline constexpr std::size_t auditionMaxPhraseNotes = 1024;

/** The built-in instrument phrase (2 bars at 120 BPM): bar 1 bass C2 (36, velocity 100) under a C major chord
    C4-E4-G4 (60/64/67, velocity 80), both 4 beats; bar 2 bass F2 (41, velocity 100, 4 beats) under the melody A4 C5
    A4 G4 (69/72/69/67, velocity 96, one per beat, 0.9 beats long). Ends at beat 8. */
[[nodiscard]] const std::vector<schema::NoteInput>& auditionReferencePhrase();

/** What the drum synth plays instead (T-145): 2 bars of a beat with all eight drums on their keys, after a rest of
    auditionDrumRestBeats. (Tracktion fades in the first milliseconds of a render, which would take the attack off a
    drum at beat 0.) Bar 1: cymbal and kick on 1, snare on 2 and 4, closed hat on the eighths, open hat before beat 4;
    bar 2: the clap instead of the snare on 2, then a fill from the high tom to the low tom. Ends at beat 8.5. */
[[nodiscard]] const std::vector<schema::NoteInput>& auditionDrumPattern();
inline constexpr double auditionDrumRestBeats = 0.5;

/** The built-in notes for an instrument, by its catalogue id. */
[[nodiscard]] const std::vector<schema::NoteInput>& auditionNotesFor (std::string_view pluginId);

/** End of a phrase in beats: the latest note end (start + length); 0 for no notes. */
[[nodiscard]] double phraseEndBeats (const std::vector<schema::NoteInput>& notes);

/**
    The built-in effect input: auditionReferenceSignalSeconds of deterministic stereo audio at `sampleRate`, peaks
    below -1 dBFS:
    - a kick-like transient on every beat (sine sweeping from about 120 Hz down to 45 Hz, 120 ms decay),
    - a snare-like burst on beats 2 and 4 (white noise with a 190 Hz body, 60-80 ms decay), identical on both channels,
    - pink noise at about -30 dBFS RMS, independent per channel (so the signal has some stereo width),
    - a sustained sine chord C3-G3-E4 (130.81, 196.00, 329.63 Hz), centred.
    The continuous parts fade in and out over 5 ms. Followed by nothing: callers pad it for the tail.
*/
[[nodiscard]] juce::AudioBuffer<float> auditionReferenceSignal (double sampleRate);

/**
    A temporary Edit with one track for an audition. Not a project: no undo history anyone sees, no playback
    controller, nothing saved. Message thread only, but render(). The constructor throws std::runtime_error if Tracktion
   cannot create the Edit or the track.
*/
class AuditionEdit final
{
public:
    /** `scratchFolder`: where the audio clip's WAV is written (deleted with this object). */
    AuditionEdit (tracktion::Engine& engine, schema::TrackKind kind, const juce::File& scratchFolder);
    ~AuditionEdit();

    AuditionEdit (const AuditionEdit&) = delete;
    AuditionEdit& operator= (const AuditionEdit&) = delete;

    [[nodiscard]] tracktion::Edit& edit() noexcept { return *temporary; }
    [[nodiscard]] tracktion::AudioTrack& track() noexcept { return *auditionTrack; }

    /** Puts `plugin` (created in edit()) first in the track's device chain. */
    void addDevice (const tracktion::Plugin::Ptr& plugin);

    /** A MIDI clip from beat 0 to phraseEndBeats(notes) with the notes. */
    void setPhrase (const std::vector<schema::NoteInput>& notes);

    /** An audio clip from 0 s playing `audio` (stereo, at `sampleRate`), written as a 32-bit float WAV into the
        scratch folder. Returns false if the file cannot be written. */
    [[nodiscard]] bool setAudio (const juce::AudioBuffer<float>& audio, double sampleRate);

    /** Seconds of a beat position at the audition tempo. */
    [[nodiscard]] static double beatsToSeconds (double beats) noexcept { return beats * 60.0 / auditionTempoBpm; }

    /** Renders [0, lengthSeconds) of the track without the master chain (renderEditForAnalysis), on the task's thread
        (T-213). Once. */
    [[nodiscard]] AnalysisRenderResult render (double lengthSeconds, const AnalysisRenderOptions& options,
                                               const TaskControl& control);

private:
    struct ScratchFile
    {
        juce::File file;
        ~ScratchFile();
    };

    juce::File scratch;
    ScratchFile audioFile; // destroyed after the Edit has released it
    std::unique_ptr<tracktion::Edit> temporary;
    tracktion::AudioTrack::Ptr auditionTrack;
    OfflineRender offlineRender; // destroyed before the Edit
};
} // namespace vibe::analysis
