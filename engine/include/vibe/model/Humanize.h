#pragma once

#include "vibe/schema/Commands.h"

#include <tracktion_engine/tracktion_engine.h>

#include <cstdint>
#include <functional>
#include <set>
#include <string>
#include <vector>

namespace vibe::model
{
/**
    Humanizing notes (T-156, docs/decisions/T-156.md): small deviations like those of a musician instead of independent
    random ones. Every deviation is a function of the seed, the note's place and its pitch:
    - timing: a drift with about equal energy in every octave from 1 to 32 beats (1/f), so neighbouring notes are late
   or early together; plus a small error per stroke, a spread inside chords, and late second strokes of fast repeats;
    - velocity: accents by the place in the bar, a drift, a small error, and weaker second strokes of fast repeats;
    - length: a drift and a small error.
    The random numbers and the arithmetic are the same on every platform (integer hashing; only + - * / and sqrt; no
    std:: distributions), and results are rounded with roundBeats().
*/

/** Most a note start moves with every setting at 1, in milliseconds. */
inline constexpr double maxHumanizeMilliseconds = 35.0;

/** Most a velocity changes with every setting at 1. */
inline constexpr int maxHumanizeVelocity = 25;

/** Most a length changes with every setting at 1: this part of it, and never more than the milliseconds. A note is
    shortened further only where its new start would make it leave the clip or run into the next note of its pitch. */
inline constexpr double maxHumanizeLengthPart = 0.12;
inline constexpr double maxHumanizeLengthMilliseconds = 60.0;

struct HumanizeSettings
{
    double amount = 0.5; ///< 0..1, multiplies the other three
    double timing = 1.0;
    double velocity = 1.0;
    double length = 1.0;
    schema::HumanizeCharacter character = schema::HumanizeCharacter::general;
    std::int64_t seed = 1;
};

/** Where a note lies in its bar. */
struct BarPlace
{
    double beatInBar = 0.0; ///< quarter notes since the bar line
    int numerator = 4;
    int denominator = 4;
};

/** What the notes' beats (relative to the clip's content) mean in the song. */
struct HumanizePlace
{
    /** The notes that start in [rangeStart, rangeEnd) are heard: the clip, or its loop. A start never moves from one
        side of these borders to the other, and an end inside never moves beyond rangeEnd. */
    double rangeStart = 0.0;
    double rangeEnd = 0.0;
    std::function<double (double beat)> beatsPerSecond;
    std::function<BarPlace (double beat)> barPlace;
};

/** The place of `clip`'s notes. In a looped clip the first repeat counts. */
[[nodiscard]] HumanizePlace humanizePlace (tracktion::MidiClip& clip);

/** True if the note is heard: it starts inside the range, or before it and lasts into it. */
[[nodiscard]] bool isHeard (const schema::Note& note, const HumanizePlace& place);

/** How strong a place in the bar is: 1 on the bar line, less on the other beats, down to -0.6 between them. */
[[nodiscard]] double metricWeight (const BarPlace& place, schema::HumanizeCharacter character);

/** The notes of `notes` (all notes of the clip, in noteList() order) with an id in `ids` that change, humanized. The
    other notes matter, too: as parts of chords and repeats, and because nothing may run into them. */
[[nodiscard]] std::vector<schema::Note> humanizedNotes (const std::vector<schema::Note>& notes,
                                                        const std::set<std::string>& ids,
                                                        const HumanizeSettings& settings, const HumanizePlace& place);
} // namespace vibe::model
