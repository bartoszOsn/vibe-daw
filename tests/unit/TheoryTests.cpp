// T-129: the scale and chord theory module (vibe/theory/Theory.h).
// AC2: pitch classes and diatonic triads and sevenths of every scale (table test).
// Also: note spelling, key names, and the table that checks the UI's copy of the module (ui/test/theory.test.ts).

#include "vibe/theory/Theory.h"

#include <nlohmann/json.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstdlib>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

using namespace vibe::theory;
using vibe::schema::KeyRoot;
using vibe::schema::Scale;

namespace
{
using Names = std::vector<std::string>;
using Classes = std::vector<int>;

Names symbolsOf (Key key, const std::vector<Chord>& chords)
{
    Names names;
    for (const auto& chord : chords)
        names.push_back (symbolOf (key, chord));
    return names;
}

/** Written by hand, not taken from the module. */
struct Expected
{
    Key key;
    std::string name;
    Classes pitchClasses;
    Names notes;
    Names triads;
    Names sevenths;
};

const std::vector<Expected>& expectedKeys()
{
    static const std::vector<Expected> table{
        {{KeyRoot::C, Scale::major},
         "C major",
         {0, 2, 4, 5, 7, 9, 11},
         {"C", "D", "E", "F", "G", "A", "B"},
         {"C", "Dm", "Em", "F", "G", "Am", "Bdim"},
         {"Cmaj7", "Dm7", "Em7", "Fmaj7", "G7", "Am7", "Bm7b5"}},
        {{KeyRoot::A, Scale::minor},
         "A minor",
         {9, 11, 0, 2, 4, 5, 7},
         {"A", "B", "C", "D", "E", "F", "G"},
         {"Am", "Bdim", "C", "Dm", "Em", "F", "G"},
         {"Am7", "Bm7b5", "Cmaj7", "Dm7", "Em7", "Fmaj7", "G7"}},
        {{KeyRoot::A, Scale::harmonicMinor},
         "A harmonic minor",
         {9, 11, 0, 2, 4, 5, 8},
         {"A", "B", "C", "D", "E", "F", "G#"},
         {"Am", "Bdim", "Caug", "Dm", "E", "F", "G#dim"},
         {"Am(maj7)", "Bm7b5", "Cmaj7#5", "Dm7", "E7", "Fmaj7", "G#dim7"}},
        {{KeyRoot::A, Scale::melodicMinor},
         "A melodic minor",
         {9, 11, 0, 2, 4, 6, 8},
         {"A", "B", "C", "D", "E", "F#", "G#"},
         {"Am", "Bm", "Caug", "D", "E", "F#dim", "G#dim"},
         {"Am(maj7)", "Bm7", "Cmaj7#5", "D7", "E7", "F#m7b5", "G#m7b5"}},
        {{KeyRoot::D, Scale::dorian},
         "D dorian",
         {2, 4, 5, 7, 9, 11, 0},
         {"D", "E", "F", "G", "A", "B", "C"},
         {"Dm", "Em", "F", "G", "Am", "Bdim", "C"},
         {"Dm7", "Em7", "Fmaj7", "G7", "Am7", "Bm7b5", "Cmaj7"}},
        {{KeyRoot::C, Scale::phrygian},
         "C phrygian",
         {0, 1, 3, 5, 7, 8, 10},
         {"C", "Db", "Eb", "F", "G", "Ab", "Bb"},
         {"Cm", "Db", "Eb", "Fm", "Gdim", "Ab", "Bbm"},
         {"Cm7", "Dbmaj7", "Eb7", "Fm7", "Gm7b5", "Abmaj7", "Bbm7"}},
        {{KeyRoot::F, Scale::lydian},
         "F lydian",
         {5, 7, 9, 11, 0, 2, 4},
         {"F", "G", "A", "B", "C", "D", "E"},
         {"F", "G", "Am", "Bdim", "C", "Dm", "Em"},
         {"Fmaj7", "G7", "Am7", "Bm7b5", "Cmaj7", "Dm7", "Em7"}},
        {{KeyRoot::D, Scale::mixolydian},
         "D mixolydian",
         {2, 4, 6, 7, 9, 11, 0},
         {"D", "E", "F#", "G", "A", "B", "C"},
         {"D", "Em", "F#dim", "G", "Am", "Bm", "C"},
         {"D7", "Em7", "F#m7b5", "Gmaj7", "Am7", "Bm7", "Cmaj7"}},
        {{KeyRoot::B, Scale::locrian},
         "B locrian",
         {11, 0, 2, 4, 5, 7, 9},
         {"B", "C", "D", "E", "F", "G", "A"},
         {"Bdim", "C", "Dm", "Em", "F", "G", "Am"},
         {"Bm7b5", "Cmaj7", "Dm7", "Em7", "Fmaj7", "G7", "Am7"}},
        // The chords of C major and A minor that use only the notes of the scale.
        {{KeyRoot::C, Scale::majorPentatonic},
         "C major pentatonic",
         {0, 2, 4, 7, 9},
         {"C", "D", "E", "G", "A"},
         {"C", "Am"},
         {"Am7"}},
        {{KeyRoot::A, Scale::minorPentatonic},
         "A minor pentatonic",
         {9, 0, 2, 4, 7},
         {"A", "C", "D", "E", "G"},
         {"Am", "C"},
         {"Am7"}},
        {{KeyRoot::A, Scale::blues},
         "A blues",
         {9, 0, 2, 3, 4, 7},
         {"A", "C", "D", "Eb", "E", "G"},
         {"Am", "C"},
         {"Am7"}},
        // Every chord would fit, so none is diatonic.
        {{KeyRoot::C, Scale::chromatic},
         "C chromatic",
         {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11},
         {"C", "Db", "D", "Eb", "E", "F", "F#", "G", "Ab", "A", "Bb", "B"},
         {},
         {}},
        // Keys with many accidentals.
        {{KeyRoot::F_, Scale::major},
         "F# major",
         {6, 8, 10, 11, 1, 3, 5},
         {"F#", "G#", "A#", "B", "C#", "D#", "E#"},
         {"F#", "G#m", "A#m", "B", "C#", "D#m", "E#dim"},
         {"F#maj7", "G#m7", "A#m7", "Bmaj7", "C#7", "D#m7", "E#m7b5"}},
        {{KeyRoot::Gb, Scale::major},
         "Gb major",
         {6, 8, 10, 11, 1, 3, 5},
         {"Gb", "Ab", "Bb", "Cb", "Db", "Eb", "F"},
         {"Gb", "Abm", "Bbm", "Cb", "Db", "Ebm", "Fdim"},
         {"Gbmaj7", "Abm7", "Bbm7", "Cbmaj7", "Db7", "Ebm7", "Fm7b5"}},
        {{KeyRoot::G_, Scale::harmonicMinor},
         "G# harmonic minor",
         {8, 10, 11, 1, 3, 4, 7},
         {"G#", "A#", "B", "C#", "D#", "E", "F##"},
         {"G#m", "A#dim", "Baug", "C#m", "D#", "E", "F##dim"},
         {"G#m(maj7)", "A#m7b5", "Bmaj7#5", "C#m7", "D#7", "Emaj7", "F##dim7"}},
    };
    return table;
}

/** By scale degree: [symbol, pitch classes]. */
nlohmann::json chordsJson (Key key, const std::vector<Chord>& chords)
{
    auto result = nlohmann::json::array();
    for (const auto& chord : chords)
        result.push_back (nlohmann::json::array ({symbolOf (key, chord), pitchClassesOf (chord)}));
    return result;
}
} // namespace

TEST_CASE ("T-129 AC2 every scale has its pitch classes, diatonic triads and sevenths", "[theory]")
{
    std::set<Scale> covered;
    for (const auto& expected : expectedKeys())
    {
        covered.insert (expected.key.scale);
        INFO (expected.name);
        CHECK (nameOf (expected.key) == expected.name);
        CHECK (pitchClassesOf (expected.key) == expected.pitchClasses);
        CHECK (noteNamesOf (expected.key) == expected.notes);
        CHECK (symbolsOf (expected.key, diatonicTriads (expected.key)) == expected.triads);
        CHECK (symbolsOf (expected.key, diatonicSevenths (expected.key)) == expected.sevenths);
    }
    CHECK (covered == std::set<Scale> (allScales().begin(), allScales().end()));
}

TEST_CASE ("T-129 AC2 the module knows every scale and root of the schema", "[theory]")
{
    const auto check = [] (const auto all)
    {
        using Enum = typename decltype (all)::value_type;
        int count = 0;
        for (; !vibe::schema::toString (static_cast<Enum> (count)).empty(); ++count)
        {
            INFO (vibe::schema::toString (static_cast<Enum> (count)));
            REQUIRE (static_cast<std::size_t> (count) < all.size());
            CHECK (all[static_cast<std::size_t> (count)] == static_cast<Enum> (count));
        }
        CHECK (static_cast<std::size_t> (count) == all.size());
    };
    check (allScales());
    check (allRoots());
}

TEST_CASE ("T-129 AC2 chords have the right notes", "[theory]")
{
    const std::map<std::string, Classes> onC{
        {"C", {0, 4, 7}},         {"Cm", {0, 3, 7}},           {"Cdim", {0, 3, 6}},       {"Caug", {0, 4, 8}},
        {"Cmaj7", {0, 4, 7, 11}}, {"C7", {0, 4, 7, 10}},       {"Cm7", {0, 3, 7, 10}},    {"Cm7b5", {0, 3, 6, 10}},
        {"Cdim7", {0, 3, 6, 9}},  {"Cm(maj7)", {0, 3, 7, 11}}, {"Cmaj7#5", {0, 4, 8, 11}}};
    std::map<std::string, Classes> actual;
    for (const auto& info : allChordTypes())
        actual[symbolOf ({KeyRoot::C, Scale::major}, {0, info.type})] = pitchClassesOf (Chord{0, info.type});
    CHECK (actual == onC);
    CHECK (pitchClassesOf (Chord{9, ChordType::minor7}) == Classes{9, 0, 4, 7});
}

TEST_CASE ("T-129 AC2 every scale has the same intervals on every root", "[theory]")
{
    for (const auto scale : allScales())
        for (const auto root : allRoots())
        {
            const Key key{root, scale};
            INFO (nameOf (key));
            const auto tonic = pitchClassOf (root);
            CHECK (pitchClassesOf (key).front() == tonic);
            CHECK (noteNamesOf (key).front() == vibe::schema::toString (root));
            const auto onC = pitchClassesOf (Key{KeyRoot::C, scale});
            auto moved = onC;
            for (auto& pitchClass : moved)
                pitchClass = (pitchClass + tonic) % 12;
            CHECK (pitchClassesOf (key) == moved);
            const auto chordsOnC = diatonicSevenths ({KeyRoot::C, scale});
            const auto chords = diatonicSevenths (key);
            REQUIRE (chords.size() == chordsOnC.size());
            for (std::size_t i = 0; i < chords.size(); ++i)
                CHECK (chords[i] == Chord{(chordsOnC[i].root + tonic) % 12, chordsOnC[i].type});
        }
}

TEST_CASE ("T-129 notes outside the scale are spelled for the key", "[theory]")
{
    const auto all = [] (Key key)
    {
        Names names;
        for (int pitchClass = 0; pitchClass < 12; ++pitchClass)
            names.push_back (spell (key, pitchClass));
        return names;
    };
    CHECK (all ({KeyRoot::C, Scale::major}) == Names{"C", "Db", "D", "Eb", "E", "F", "F#", "G", "Ab", "A", "Bb", "B"});
    CHECK (all ({KeyRoot::D, Scale::minor}) == Names{"C", "C#", "D", "Eb", "E", "F", "F#", "G", "G#", "A", "Bb", "B"});
    CHECK (all ({KeyRoot::E, Scale::major}) == Names{"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"});
    CHECK (spell ({KeyRoot::A, Scale::minor}, 68) == "G#"); // a MIDI note number
    CHECK (spell ({KeyRoot::B, Scale::locrian}, 5) == "F"); // the scale's own note, not E#
}

TEST_CASE ("T-129 a key with more than seven accidentals gets its usual name", "[theory]")
{
    const auto usual = [] (KeyRoot root, Scale scale) { return nameOf (usualSpelling ({root, scale})); };
    CHECK (usual (KeyRoot::A_, Scale::major) == "Bb major");
    CHECK (usual (KeyRoot::D_, Scale::major) == "Eb major");
    CHECK (usual (KeyRoot::G_, Scale::major) == "Ab major");
    CHECK (usual (KeyRoot::C_, Scale::major) == "C# major"); // seven sharps
    CHECK (usual (KeyRoot::Gb, Scale::major) == "Gb major");
    CHECK (usual (KeyRoot::F_, Scale::major) == "F# major");
    CHECK (usual (KeyRoot::F_, Scale::minor) == "F# minor");
    CHECK (usual (KeyRoot::G_, Scale::minor) == "G# minor");
    CHECK (usual (KeyRoot::Gb, Scale::minor) == "F# minor");
    CHECK (usual (KeyRoot::Db, Scale::harmonicMinor) == "C# harmonic minor");
    for (const auto scale : allScales())
        for (const auto root : allRoots())
        {
            const auto key = usualSpelling ({root, scale});
            INFO (nameOf ({root, scale}) << " -> " << nameOf (key));
            CHECK (pitchClassOf (key.root) == pitchClassOf (root));
            CHECK (usualSpelling (key) == key);
        }
}

// The table that both this module and the UI's (ui/test/theory.test.ts) must match. VIBE_UPDATE_GOLDENS=1 writes it.
TEST_CASE ("T-129 AC2 the table shared with the UI is up to date", "[theory]")
{
    std::string text = "{\n\"chordTypes\": {";
    std::string separator = "\n";
    for (const auto& info : allChordTypes())
    {
        text += separator + nlohmann::json (std::string (info.name)).dump() + ": " +
                nlohmann::json{{"suffix", std::string (info.suffix)}, {"intervals", info.intervals}}.dump();
        separator = ",\n";
    }
    text += "\n},\n\"keys\": [";
    separator = "\n";
    for (const auto scale : allScales())
        for (const auto root : allRoots())
        {
            const Key key{root, scale};
            auto spelling = Names{};
            for (int pitchClass = 0; pitchClass < 12; ++pitchClass)
                spelling.push_back (spell (key, pitchClass));
            const nlohmann::json entry{{"root", root},
                                       {"scale", scale},
                                       {"name", nameOf (key)},
                                       {"usualRoot", usualSpelling (key).root},
                                       {"pitchClasses", pitchClassesOf (key)},
                                       {"notes", noteNamesOf (key)},
                                       {"spelling", spelling},
                                       {"triads", chordsJson (key, diatonicTriads (key))},
                                       {"sevenths", chordsJson (key, diatonicSevenths (key))}};
            text += separator + entry.dump();
            separator = ",\n";
        }
    text += "\n]\n}\n";

    const std::string path = VIBE_FIXTURES_DIR "/theory-table.json";
    const auto* const update = std::getenv ("VIBE_UPDATE_GOLDENS"); // NOLINT(concurrency-mt-unsafe): test-only read
    if (update != nullptr && std::string (update) == "1")
        std::ofstream (path, std::ios::binary) << text;
    std::ifstream file (path, std::ios::binary);
    std::stringstream saved;
    saved << file.rdbuf();
    REQUIRE_FALSE (saved.str().empty());
    // Compared as JSON: a Windows checkout may have other line ends.
    CHECK (nlohmann::json::parse (saved.str()) == nlohmann::json::parse (text));
}
