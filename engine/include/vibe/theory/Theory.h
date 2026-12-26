#pragma once

#include "vibe/schema/Commands.h"

#include <array>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace vibe::theory
{
/**
    Scales and chords (T-129): pitch classes, note spelling and diatonic chords. Pure functions of a key.

    ui/src/theory/theory.ts is the same module for the UI. Both are checked against tests/fixtures/theory-table.json,
    which TheoryTests.cpp writes (VIBE_UPDATE_GOLDENS=1): change both sides together. See docs/decisions/T-129.md.

    A pitch class is 0..11 with C = 0, i.e. MIDI note number modulo 12.

    Spelling uses the line of fifths: ... Bb F C G D A E B F# C# ..., with C = 0, G = 1, F = -1. One position gives both
    the pitch class (7 * position modulo 12) and the name, so C# (7) and Db (-5) are different notes of the same sound.
*/
struct Key
{
    schema::KeyRoot root = schema::KeyRoot::C;
    schema::Scale scale = schema::Scale::major;

    bool operator== (const Key&) const = default;
};

/** Every scale, in the order of the schema. */
[[nodiscard]] std::span<const schema::Scale> allScales();
/** Every root, in the order of the schema. */
[[nodiscard]] std::span<const schema::KeyRoot> allRoots();

[[nodiscard]] int pitchClassOf (schema::KeyRoot root);

/** The key under the name it is usually written with: the other name of the root if its key signature (for a mode, that
    of its major scale; minor for harmonic, melodic and pentatonic minor and blues) had more than seven sharps or flats.
    A# major becomes Bb major; F# and Gb major both stay. */
[[nodiscard]] Key usualSpelling (Key key);

/** "F# minor", "Eb harmonic minor". For major and minor the same names as analysis.analyzeFile gives. */
[[nodiscard]] std::string nameOf (Key key);

/** The pitch classes of the scale, from the root up. */
[[nodiscard]] std::vector<int> pitchClassesOf (Key key);

/** The notes of the scale, from the root up, as spelled in this key: D minor has Bb, not A#. */
[[nodiscard]] std::vector<std::string> noteNamesOf (Key key);

/** The name of any note (pitch class) in this key. Notes outside the scale are spelled as in the harmonic chromatic
    scale of the root: C# in D minor, Bb in C major. */
[[nodiscard]] std::string spell (Key key, int pitchClass);

enum class ChordType
{
    major,
    minor,
    diminished,
    augmented,
    major7,
    dominant7,
    minor7,
    halfDiminished7,
    diminished7,
    minorMajor7,
    augmentedMajor7
};

struct ChordTypeInfo
{
    ChordType type;
    std::string_view name;      ///< the enumerator, as in ui/src/theory/theory.ts
    std::string_view suffix;    ///< what follows the root in a chord symbol: "m7" in "Am7"
    std::vector<int> intervals; ///< semitones above the root
};

[[nodiscard]] std::span<const ChordTypeInfo> allChordTypes();
[[nodiscard]] const ChordTypeInfo& infoOf (ChordType type);

struct Chord
{
    int root = 0; ///< pitch class
    ChordType type = ChordType::major;

    bool operator== (const Chord&) const = default;
};

/** The chord's pitch classes from its root up. */
[[nodiscard]] std::vector<int> pitchClassesOf (Chord chord);
/** The chord symbol, its root spelled in `key`: "Bbmaj7". */
[[nodiscard]] std::string symbolOf (Key key, Chord chord);

/**
    The diatonic chords, by scale degree: thirds stacked on every note of a scale with seven notes.

    The pentatonic scales and blues have the chords of their major or minor scale that use only their own notes: A minor
    pentatonic has Am, C and Am7. The chromatic scale has none: every chord would fit.
*/
[[nodiscard]] std::vector<Chord> diatonicTriads (Key key);
[[nodiscard]] std::vector<Chord> diatonicSevenths (Key key);
} // namespace vibe::theory
