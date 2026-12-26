#include "vibe/theory/Theory.h"

#include <algorithm>
#include <cstddef>
#include <stdexcept>

namespace vibe::theory
{
namespace
{
using schema::KeyRoot;
using schema::Scale;

/** Keys have at most this many sharps or flats. */
constexpr int maxAccidentals = 7;

struct ScaleInfo
{
    Scale scale;
    std::string_view name;
    /** The notes from the root up, as positions on the line of fifths relative to the root. */
    std::vector<int> fifths;
    /** The key signature relative to that of the major scale on the same root: minor has three flats more. */
    int signature = 0;
    /** The scale with seven notes that chords are built from; none for the chromatic scale. */
    std::optional<Scale> chordScale;
};

const std::array<ScaleInfo, 13>& scaleTable()
{
    static const std::array<ScaleInfo, 13> table{{
        {Scale::major, "major", {0, 2, 4, -1, 1, 3, 5}, 0, Scale::major},
        {Scale::minor, "minor", {0, 2, -3, -1, 1, -4, -2}, -3, Scale::minor},
        {Scale::harmonicMinor, "harmonic minor", {0, 2, -3, -1, 1, -4, 5}, -3, Scale::harmonicMinor},
        {Scale::melodicMinor, "melodic minor", {0, 2, -3, -1, 1, 3, 5}, -3, Scale::melodicMinor},
        {Scale::dorian, "dorian", {0, 2, -3, -1, 1, 3, -2}, -2, Scale::dorian},
        {Scale::phrygian, "phrygian", {0, -5, -3, -1, 1, -4, -2}, -4, Scale::phrygian},
        {Scale::lydian, "lydian", {0, 2, 4, 6, 1, 3, 5}, 1, Scale::lydian},
        {Scale::mixolydian, "mixolydian", {0, 2, 4, -1, 1, 3, -2}, -1, Scale::mixolydian},
        {Scale::locrian, "locrian", {0, -5, -3, -1, -6, -4, -2}, -5, Scale::locrian},
        {Scale::majorPentatonic, "major pentatonic", {0, 2, 4, 1, 3}, 0, Scale::major},
        {Scale::minorPentatonic, "minor pentatonic", {0, -3, -1, 1, -2}, -3, Scale::minor},
        {Scale::blues, "blues", {0, -3, -1, -6, 1, -2}, -3, Scale::minor},
        {Scale::chromatic, "chromatic", {0, -5, 2, -3, 4, -1, 6, 1, -4, 3, -2, 5}, 0, std::nullopt},
    }};
    return table;
}

const ScaleInfo& infoOf (Scale scale)
{
    const auto& table = scaleTable();
    const auto found =
        std::find_if (table.begin(), table.end(), [scale] (const ScaleInfo& info) { return info.scale == scale; });
    if (found == table.end())
        throw std::logic_error ("scale without an entry in the table");
    return *found;
}

struct RootInfo
{
    KeyRoot root;
    int fifths;
};

constexpr std::array<RootInfo, 17> rootTable{{{KeyRoot::C, 0},
                                              {KeyRoot::C_, 7},
                                              {KeyRoot::Db, -5},
                                              {KeyRoot::D, 2},
                                              {KeyRoot::D_, 9},
                                              {KeyRoot::Eb, -3},
                                              {KeyRoot::E, 4},
                                              {KeyRoot::F, -1},
                                              {KeyRoot::F_, 6},
                                              {KeyRoot::Gb, -6},
                                              {KeyRoot::G, 1},
                                              {KeyRoot::G_, 8},
                                              {KeyRoot::Ab, -4},
                                              {KeyRoot::A, 3},
                                              {KeyRoot::A_, 10},
                                              {KeyRoot::Bb, -2},
                                              {KeyRoot::B, 5}}};

int fifthsOf (KeyRoot root)
{
    const auto found =
        std::find_if (rootTable.begin(), rootTable.end(), [root] (const RootInfo& info) { return info.root == root; });
    if (found == rootTable.end())
        throw std::logic_error ("root without an entry in the table");
    return found->fifths;
}

int positiveModulo (int value, int divisor)
{
    return ((value % divisor) + divisor) % divisor;
}

int pitchClassAt (int fifths)
{
    return positiveModulo (fifths * 7, 12);
}

std::string noteNameAt (int fifths)
{
    constexpr std::string_view letters = "FCGDAEB"; // F is at -1
    const auto letter = positiveModulo (fifths + 1, 7);
    const auto sharps = (fifths + 1 - letter) / 7; // negative: flats
    return std::string (1, letters[static_cast<std::size_t> (letter)]) +
           std::string (static_cast<std::size_t> (std::abs (sharps)), sharps < 0 ? 'b' : '#');
}

/** Stacks `noteCount` thirds on every degree of the chord scale; keeps the chords whose notes are all in the scale. */
std::vector<Chord> stackThirds (Key key, std::size_t noteCount)
{
    const auto& scale = infoOf (key.scale);
    if (!scale.chordScale)
        return {};
    const auto own = pitchClassesOf (key);
    const auto degrees = pitchClassesOf (Key{key.root, *scale.chordScale});

    std::vector<Chord> chords;
    for (std::size_t degree = 0; degree < degrees.size(); ++degree)
    {
        const auto root = degrees[degree];
        std::vector<int> intervals;
        bool inScale = true;
        for (std::size_t i = 0; i < noteCount; ++i)
        {
            const auto note = degrees[(degree + 2 * i) % degrees.size()];
            intervals.push_back (positiveModulo (note - root, 12));
            inScale = inScale && std::find (own.begin(), own.end(), note) != own.end();
        }
        if (!inScale)
            continue;
        const auto types = allChordTypes();
        const auto type = std::find_if (types.begin(), types.end(),
                                        [&] (const ChordTypeInfo& info) { return info.intervals == intervals; });
        if (type == types.end())
            throw std::logic_error ("a diatonic chord has no chord type");
        chords.push_back ({root, type->type});
    }
    return chords;
}
} // namespace

std::span<const Scale> allScales()
{
    static const auto scales = []
    {
        std::array<Scale, 13> list{};
        std::transform (scaleTable().begin(), scaleTable().end(), list.begin(),
                        [] (const ScaleInfo& info) { return info.scale; });
        return list;
    }();
    return scales;
}

std::span<const KeyRoot> allRoots()
{
    static const auto roots = []
    {
        std::array<KeyRoot, 17> list{};
        std::transform (rootTable.begin(), rootTable.end(), list.begin(),
                        [] (const RootInfo& info) { return info.root; });
        return list;
    }();
    return roots;
}

int pitchClassOf (KeyRoot root)
{
    return pitchClassAt (fifthsOf (root));
}

Key usualSpelling (Key key)
{
    const auto signature = fifthsOf (key.root) + infoOf (key.scale).signature;
    if (std::abs (signature) <= maxAccidentals)
        return key;
    // The other name of the same sound is twelve fifths away. Only sharps and flats get here, and all have one.
    const auto wanted = fifthsOf (key.root) + (signature > 0 ? -12 : 12);
    const auto other = std::find_if (rootTable.begin(), rootTable.end(),
                                     [wanted] (const RootInfo& info) { return info.fifths == wanted; });
    if (other == rootTable.end())
        throw std::logic_error ("root without another name");
    return {other->root, key.scale};
}

std::string nameOf (Key key)
{
    return noteNameAt (fifthsOf (key.root)) + " " + std::string (infoOf (key.scale).name);
}

std::vector<int> pitchClassesOf (Key key)
{
    std::vector<int> result;
    for (const auto fifths : infoOf (key.scale).fifths)
        result.push_back (pitchClassAt (fifthsOf (key.root) + fifths));
    return result;
}

std::vector<std::string> noteNamesOf (Key key)
{
    std::vector<std::string> result;
    for (const auto fifths : infoOf (key.scale).fifths)
        result.push_back (noteNameAt (fifthsOf (key.root) + fifths));
    return result;
}

std::string spell (Key key, int pitchClass)
{
    const auto root = fifthsOf (key.root);
    const auto wanted = positiveModulo (pitchClass, 12);
    for (const auto* scale : {&infoOf (key.scale), &infoOf (Scale::chromatic)})
        for (const auto fifths : scale->fifths)
            if (pitchClassAt (root + fifths) == wanted)
                return noteNameAt (root + fifths);
    throw std::logic_error ("the chromatic scale lacks a note");
}

std::span<const ChordTypeInfo> allChordTypes()
{
    static const std::array<ChordTypeInfo, 11> table{{
        {ChordType::major, "major", "", {0, 4, 7}},
        {ChordType::minor, "minor", "m", {0, 3, 7}},
        {ChordType::diminished, "diminished", "dim", {0, 3, 6}},
        {ChordType::augmented, "augmented", "aug", {0, 4, 8}},
        {ChordType::major7, "major7", "maj7", {0, 4, 7, 11}},
        {ChordType::dominant7, "dominant7", "7", {0, 4, 7, 10}},
        {ChordType::minor7, "minor7", "m7", {0, 3, 7, 10}},
        {ChordType::halfDiminished7, "halfDiminished7", "m7b5", {0, 3, 6, 10}},
        {ChordType::diminished7, "diminished7", "dim7", {0, 3, 6, 9}},
        {ChordType::minorMajor7, "minorMajor7", "m(maj7)", {0, 3, 7, 11}},
        {ChordType::augmentedMajor7, "augmentedMajor7", "maj7#5", {0, 4, 8, 11}},
    }};
    return table;
}

const ChordTypeInfo& infoOf (ChordType type)
{
    const auto types = allChordTypes();
    const auto found =
        std::find_if (types.begin(), types.end(), [type] (const ChordTypeInfo& info) { return info.type == type; });
    if (found == types.end())
        throw std::logic_error ("chord type without an entry in the table");
    return *found;
}

std::vector<int> pitchClassesOf (Chord chord)
{
    std::vector<int> result;
    for (const auto interval : infoOf (chord.type).intervals)
        result.push_back (positiveModulo (chord.root + interval, 12));
    return result;
}

std::string symbolOf (Key key, Chord chord)
{
    return spell (key, chord.root) + std::string (infoOf (chord.type).suffix);
}

std::vector<Chord> diatonicTriads (Key key)
{
    return stackThirds (key, 3);
}

std::vector<Chord> diatonicSevenths (Key key)
{
    return stackThirds (key, 4);
}
} // namespace vibe::theory
