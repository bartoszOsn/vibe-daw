#pragma once

#include <juce_audio_basics/juce_audio_basics.h>

namespace vibe::audio
{
/**
    Joining two versions of the same sound whose tones have different phases (T-134, ADR T-134-3). A plain crossfade
    cancels tones that meet out of phase, and moving one version until they fit cannot serve all notes of a chord.
    So every tone of the first version is turned on its own, slowly enough not to be heard, until it meets the other.
*/

/** Where the join lies, in samples. */
struct PhaseJoin
{
    int at = 0;     ///< middle of the crossfade
    int fade = 0;   ///< its length
    int turn = 0;   ///< how long before `at` the phases are turned; 0: only the crossfade
    int window = 0; ///< of the analysis, a power of two: long enough to tell the notes apart
};

/** Replaces `signal` by `other` from `join.at` on. Both have the same size and time axis. Changes nothing before
    at - turn - window / 2, and uses nothing of either after at + window / 2. `at` may be closer to the end than that.
   Allocates. */
void joinInPhase (juce::AudioBuffer<float>& signal, const juce::AudioBuffer<float>& other, const PhaseJoin& join);
} // namespace vibe::audio
