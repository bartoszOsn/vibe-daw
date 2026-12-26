#include "vibe/model/Humanize.h"

#include "vibe/model/ClipLoops.h"
#include "vibe/model/Clips.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <map>
#include <optional>
#include <tuple>

namespace vibe::model
{
namespace
{
using Character = schema::HumanizeCharacter;

/** The largest deviations of a character; milliseconds, velocity steps and a part of the note length. */
struct Profile
{
    double drift, stroke, chord, repeat;                          // timing
    double accent, velocityDrift, velocityStroke, velocityRepeat; // velocity
    double lengthPart;                                            // length
    bool rolledChords;                                            // mostly from the low to the high note

    [[nodiscard]] constexpr bool withinLimits() const
    {
        return drift + stroke + chord + repeat <= maxHumanizeMilliseconds &&
               accent + velocityDrift + velocityStroke + 0.4 * velocityRepeat <= maxHumanizeVelocity &&
               0.6 * accent + velocityDrift + velocityStroke + velocityRepeat <= maxHumanizeVelocity &&
               lengthPart <= maxHumanizeLengthPart;
    }
};

constexpr Profile drums{10.0, 4.0, 5.0, 3.0, 12.0, 4.0, 4.0, 8.0, 0.05, false};
constexpr Profile keys{16.0, 5.0, 12.0, 2.0, 10.0, 6.0, 5.0, 4.0, 0.12, true};
constexpr Profile bass{14.0, 4.0, 4.0, 3.0, 8.0, 5.0, 4.0, 5.0, 0.10, false};
constexpr Profile general{14.0, 5.0, 8.0, 3.0, 10.0, 5.0, 4.0, 6.0, 0.10, false};
static_assert (drums.withinLimits() && keys.withinLimits() && bass.withinLimits() && general.withinLimits());

const Profile& profileOf (Character character)
{
    switch (character)
    {
    case Character::drums:
        return drums;
    case Character::keys:
        return keys;
    case Character::bass:
        return bass;
    case Character::general:
        break;
    }
    return general;
}

/** What a random number is for; each use has numbers of its own. */
enum class Stream : std::uint64_t
{
    timingDrift = 1,
    timingStroke,
    chordNote,
    chordDirection,
    timingRepeat,
    velocityDrift,
    velocityStroke,
    velocityRepeat,
    lengthDrift,
    lengthStroke,
};

/** The finalizer of SplitMix64 (public domain, S. Vigna). */
constexpr std::uint64_t mix (std::uint64_t value)
{
    value += 0x9e3779b97f4a7c15ULL;
    value = (value ^ (value >> 30U)) * 0xbf58476d1ce4e5b9ULL;
    value = (value ^ (value >> 27U)) * 0x94d049bb133111ebULL;
    return value ^ (value >> 31U);
}

class Random
{
public:
    explicit Random (std::int64_t seedToUse)
        : seed (mix (static_cast<std::uint64_t> (seedToUse)))
    {
    }

    /** Uniform in [0, 1); always the same number for the same arguments. */
    [[nodiscard]] double unit (Stream stream, std::int64_t a, std::int64_t b = 0) const
    {
        const auto hash = mix (mix (mix (seed ^ static_cast<std::uint64_t> (stream)) ^ static_cast<std::uint64_t> (a)) ^
                               static_cast<std::uint64_t> (b));
        return static_cast<double> (hash >> 11U) / 9007199254740992.0; // 2^53
    }

    /** Uniform in [-1, 1). */
    [[nodiscard]] double signedUnit (Stream stream, std::int64_t a, std::int64_t b = 0) const
    {
        return 2.0 * unit (stream, a, b) - 1.0;
    }

    /** Correlated noise in (-1, 1) at a beat: the sum of smooth noises whose periods double, all equally strong, which
       is about 1/f. */
    [[nodiscard]] double drift (Stream stream, double beat) const
    {
        constexpr std::array periods{1.0, 2.0, 4.0, 8.0, 16.0, 32.0};
        constexpr double deviation = 1.2; // standard deviation of the sum
        double sum = 0.0;
        for (std::size_t i = 0; i < periods.size(); ++i)
        {
            const auto octave = static_cast<std::int64_t> (i);
            const auto x = beat / periods[i] + unit (stream, -1, octave); // no octave starts at beat 0
            const auto index = std::floor (x);
            const auto part = x - index;
            const auto blend = part * part * (3.0 - 2.0 * part);
            const auto from = signedUnit (stream, static_cast<std::int64_t> (index), octave);
            const auto to = signedUnit (stream, static_cast<std::int64_t> (index) + 1, octave);
            sum += from + blend * (to - from);
        }
        const auto normal = sum / deviation;
        return normal / std::sqrt (1.0 + normal * normal);
    }

private:
    std::uint64_t seed;
};

constexpr double never = std::numeric_limits<double>::infinity();

/** Same start or end within this many beats. */
constexpr double sameBeat = 1.0e-6;

/** Notes that start within this time are one chord (a chord that was played in or humanized before). */
constexpr double chordSeconds = 0.02;

/** Notes of one pitch that follow each other faster than this are repeats; three or more alternate. */
constexpr double repeatSeconds = 0.22;
constexpr int minRepeats = 3;

/** How far a note may move towards its neighbour, as a part of the distance: less than half, so the order stays. */
constexpr double neighbourPart = 0.45;

/** One note with what its deviations depend on. */
struct Item
{
    const schema::Note* note = nullptr;
    bool selected = false;
    int region = 0;            ///< 0 before the range, 1 in it, 2 behind it
    std::int64_t place = 0;    ///< the start in millionths of a beat: random numbers do not depend on note ids
    std::int64_t key = 0;      ///< pitch and count of equal notes
    std::size_t chord = 0;     ///< index into the chords
    std::optional<int> repeat; ///< which stroke of a fast repeat
    std::optional<std::size_t> previous; ///< the note of this pitch before it, and
    std::optional<std::size_t> next;     ///< the one behind it
    double start = 0.0;
    double length = 0.0;
};

struct Chord
{
    std::vector<std::size_t> items;
    double first = 0.0;
    double last = 0.0;
    int region = 0;
    double beatsPerSecond = 2.0;
};

double endOf (const schema::Note& note)
{
    return note.start + note.length;
}

class Humanizer
{
public:
    Humanizer (const std::vector<schema::Note>& notes, const std::set<std::string>& ids,
               const HumanizeSettings& settingsToUse, const HumanizePlace& placeToUse)
        : settings (settingsToUse)
        , place (placeToUse)
        , profile (profileOf (settingsToUse.character))
        , random (settingsToUse.seed)
    {
        items.reserve (notes.size());
        for (const auto& note : notes)
        {
            Item item;
            item.note = &note;
            item.selected = ids.contains (note.id) && note.length > 0.0;
            item.region = note.start < place.rangeStart ? 0 : note.start < place.rangeEnd ? 1 : 2;
            item.place = std::llround (note.start * 1.0e6);
            item.start = note.start;
            item.length = note.length;
            items.push_back (item);
        }
        linkPitches();
        findChords();
        findRepeats();
    }

    std::vector<schema::Note> run()
    {
        if (settings.amount * settings.timing > 0.0)
            for (std::size_t i = 0; i < chords.size(); ++i)
                moveChord (i);

        std::vector<schema::Note> changed;
        for (auto& item : items)
        {
            if (!item.selected)
                continue;
            setLength (item);
            auto note = *item.note;
            note.start = item.start;
            note.length = item.length;
            note.velocity = velocityOf (item);
            if (std::tie (note.start, note.length, note.velocity) !=
                std::tie (item.note->start, item.note->length, item.note->velocity))
                changed.push_back (std::move (note));
        }
        return changed;
    }

private:
    void linkPitches()
    {
        std::map<std::int64_t, std::size_t> earlier; // by pitch: the last note that starts before those in `together`
        std::map<std::pair<std::int64_t, std::int64_t>, int> equal;
        std::map<std::int64_t, std::vector<std::size_t>> together; // the notes of the pitch at its latest start
        for (std::size_t i = 0; i < items.size(); ++i)
        {
            auto& item = items[i];
            const auto pitch = item.note->pitch;
            item.key = pitch + 128 * equal[{pitch, item.place}]++;

            auto& group = together[pitch];
            if (!group.empty() && item.note->start > items[group.back()].note->start)
            {
                for (const auto before : group)
                    items[before].next = i;
                earlier[pitch] = group.back();
                group.clear();
            }
            if (const auto before = earlier.find (pitch); before != earlier.end())
                item.previous = before->second;
            group.push_back (i);
        }
    }

    void findChords()
    {
        for (std::size_t i = 0; i < items.size(); ++i)
        {
            auto& item = items[i];
            const auto start = item.note->start;
            const auto joins = [&]
            {
                if (chords.empty())
                    return false;
                const auto& chord = chords.back();
                if (chord.region != item.region || start - chord.first > chordSeconds * chord.beatsPerSecond)
                    return false;
                return std::none_of (chord.items.begin(), chord.items.end(),
                                     [&] (std::size_t other) {
                                         return items[other].note->pitch == item.note->pitch &&
                                                items[other].note->start != start;
                                     }); // a quick repeat
            };
            if (!joins())
            {
                Chord chord;
                chord.first = start;
                chord.region = item.region;
                chord.beatsPerSecond = place.beatsPerSecond (start);
                chords.push_back (std::move (chord));
            }
            auto& chord = chords.back();
            chord.items.push_back (i);
            chord.last = start;
            item.chord = chords.size() - 1;
        }
    }

    void findRepeats()
    {
        const auto follows = [this] (const Item& item)
        {
            return item.previous && items[*item.previous].region == item.region &&
                   item.note->start - items[*item.previous].note->start <
                       repeatSeconds * chords[item.chord].beatsPerSecond;
        };
        for (std::size_t i = 0; i < items.size(); ++i)
        {
            if (follows (items[i]))
                continue;
            std::vector<std::size_t> run{i};
            for (auto next = items[i].next; next && follows (items[*next]); next = items[*next].next)
                run.push_back (*next);
            if (run.size() >= static_cast<std::size_t> (minRepeats))
                for (std::size_t stroke = 0; stroke < run.size(); ++stroke)
                    items[run[stroke]].repeat = static_cast<int> (stroke);
        }
    }

    /** Where a note of a chord lies in the spread of the chord, -1..1. */
    [[nodiscard]] double chordPart (const Chord& chord, const Item& item) const
    {
        const auto own = random.signedUnit (Stream::chordNote, item.place, item.key);
        if (!profile.rolledChords)
            return own;
        const auto lower = std::count_if (chord.items.begin(), chord.items.end(), [&] (std::size_t other)
                                          { return items[other].note->pitch < item.note->pitch; });
        const auto rank = 2.0 * static_cast<double> (lower) / static_cast<double> (chord.items.size() - 1) - 1.0;
        const bool upwards = random.unit (Stream::chordDirection, items[chord.items.front()].place) < 0.75;
        return 0.6 * (upwards ? rank : -rank) + 0.4 * own;
    }

    void moveChord (std::size_t index)
    {
        const auto& chord = chords[index];
        const bool severalNotes = chord.items.size() > 1;

        auto before = never;
        auto behind = never;
        if (index > 0 && chords[index - 1].region == chord.region)
            before = chord.first - chords[index - 1].last;
        if (index + 1 < chords.size() && chords[index + 1].region == chord.region)
            behind = chords[index + 1].first - chord.last;
        const auto room = neighbourPart * std::min (before, behind);

        // Borders that no note may cross. The start of the range can be reached, the end cannot.
        const auto border = chord.region == 0 ? 0.0 : chord.region == 1 ? place.rangeStart : place.rangeEnd;
        const auto end = chord.region == 0 ? place.rangeStart : chord.region == 1 ? place.rangeEnd : never;

        const auto shared = profile.drift * random.drift (Stream::timingDrift, chord.first) +
                            profile.stroke * random.signedUnit (Stream::timingStroke, items[chord.items.front()].place);
        for (const auto i : chord.items)
        {
            auto& item = items[i];
            if (!item.selected)
                continue;
            auto milliseconds = shared;
            auto most = profile.drift + profile.stroke;
            if (severalNotes)
            {
                milliseconds += profile.chord * chordPart (chord, item);
                most += profile.chord;
            }
            if (item.repeat)
            {
                if (*item.repeat % 2 == 1)
                    milliseconds +=
                        profile.repeat * (0.5 + 0.5 * random.unit (Stream::timingRepeat, item.place, item.key));
                most += profile.repeat;
            }

            // Scaled and not cut off where there is less room, so the notes of a chord do not end up together.
            const auto reach =
                std::min (settings.amount * settings.timing * most / 1000.0 * chord.beatsPerSecond, room);
            auto earlier = std::min (reach, chord.first - border);
            const auto later = std::min (reach, neighbourPart * (end - chord.last));
            if (item.previous && !items[*item.previous].selected)
                if (const auto gap = item.note->start - endOf (*items[*item.previous].note); gap > -sameBeat)
                    earlier = std::min (earlier, std::max (0.0, gap));
            const auto part = milliseconds / most;
            const auto offset = (part + 1.0) / 2.0 * (earlier + later) - earlier;

            const auto start = std::max (border, roundBeats (item.note->start + offset));
            if (start < end)
                item.start = start;
        }
    }

    void setLength (Item& item) const
    {
        const auto weight = settings.amount * settings.length;
        if (weight > 0.0)
        {
            const auto most = std::min (profile.lengthPart * item.length,
                                        maxHumanizeLengthMilliseconds / 1000.0 * chords[item.chord].beatsPerSecond);
            const auto part = 0.6 * random.drift (Stream::lengthDrift, chords[item.chord].first) +
                              0.4 * random.signedUnit (Stream::lengthStroke, item.place, item.key);
            if (const auto length = roundBeats (item.length + weight * most * part); length > 0.0)
                item.length = length;
        }

        // What ended inside the range, or before the next note of the pitch, still does.
        const auto end = endOf (*item.note);
        const auto endBefore = [&item] (double limit)
        {
            if (item.start + item.length > limit && limit > item.start)
                item.length = limit - item.start;
        };
        if (item.start == item.note->start && item.length <= item.note->length)
            if (!item.next || items[*item.next].start >= items[*item.next].note->start)
                return;
        if (item.region <= 1 && end <= place.rangeEnd + sameBeat)
            endBefore (place.rangeEnd);
        if (item.next && end <= items[*item.next].note->start + sameBeat)
            endBefore (items[*item.next].start);
    }

    [[nodiscard]] std::int64_t velocityOf (const Item& item) const
    {
        const auto weight = settings.amount * settings.velocity;
        if (!(weight > 0.0))
            return item.note->velocity;
        auto change = profile.accent * metricWeight (place.barPlace (item.note->start), settings.character) +
                      profile.velocityDrift * random.drift (Stream::velocityDrift, chords[item.chord].first) +
                      profile.velocityStroke * random.signedUnit (Stream::velocityStroke, item.place, item.key);
        if (item.repeat && *item.repeat > 0)
        {
            const auto uneven = random.unit (Stream::velocityRepeat, item.place, item.key);
            change += profile.velocityRepeat * (*item.repeat % 2 == 1 ? -0.5 - 0.5 * uneven : 0.4 * uneven);
        }
        return std::clamp<std::int64_t> (item.note->velocity + std::llround (weight * change), 1, 127);
    }

    const HumanizeSettings& settings;
    const HumanizePlace& place;
    const Profile& profile;
    const Random random;
    std::vector<Item> items; // in the order of the notes: by start
    std::vector<Chord> chords;
};
} // namespace

HumanizePlace humanizePlace (tracktion::MidiClip& clip)
{
    HumanizePlace result;
    result.rangeEnd = playedNotesEnd (clip);
    auto songOffset = roundBeats (clipSpan (clip).start); // song position of note beat 0
    if (const auto loop = clipLoop (clip))
    {
        result.rangeStart = roundBeats (loop->start);
        songOffset = roundBeats (songOffset - loop->offset - loop->start);
        if (songOffset + result.rangeStart < 0.0)
            songOffset = roundBeats (songOffset + loop->length); // the first repeat would begin before the song
    }

    auto& tempo = clip.edit.tempoSequence;
    result.beatsPerSecond = [&tempo, songOffset] (double beat)
    {
        const auto position = tracktion::BeatPosition::fromBeats (std::max (0.0, songOffset + beat));
        return tempo.getBeatsPerSecondAt (tempo.toTime (position));
    };
    result.barPlace = [&tempo, songOffset] (double beat)
    {
        const auto position = songOffset + beat;
        const tracktion::TimeSigSetting* signature = tempo.getTimeSig (0);
        for (int i = 1; i < tempo.getNumTimeSigs(); ++i)
            if (tempo.getTimeSig (i)->getStartBeat().inBeats() <= position + sameBeat)
                signature = tempo.getTimeSig (i);
        BarPlace bar;
        bar.numerator = signature->numerator.get();
        bar.denominator = signature->denominator.get();
        const auto barLength = 4.0 * bar.numerator / bar.denominator;
        const auto beats = position - signature->getStartBeat().inBeats();
        bar.beatInBar = std::max (0.0, beats - std::floor (beats / barLength) * barLength);
        return bar;
    };
    return result;
}

bool isHeard (const schema::Note& note, const HumanizePlace& place)
{
    return note.start < place.rangeEnd && (note.start >= place.rangeStart || endOf (note) > place.rangeStart);
}

double metricWeight (const BarPlace& place, schema::HumanizeCharacter character)
{
    const auto unit = 4.0 / place.denominator;
    const auto barLength = unit * place.numerator;
    // 6/8, 9/8 and 12/8 are felt in dotted quarters.
    const bool compound = place.denominator >= 8 && place.numerator > 3 && place.numerator % 3 == 0;
    const auto beat = compound ? 3.0 * unit : unit;
    const auto beats = compound ? place.numerator / 3 : place.numerator;
    // A note that is played a little early or late still has its place.
    const auto tolerance = std::min (0.0625, unit / 8.0);

    const auto isMultipleOf = [&] (double step)
    { return std::abs (place.beatInBar - std::round (place.beatInBar / step) * step) < tolerance; };

    if (place.beatInBar < tolerance || barLength - place.beatInBar < tolerance)
        return 1.0;
    if (isMultipleOf (beat))
    {
        const auto index = std::lround (place.beatInBar / beat);
        if (beats % 2 == 0 && index == beats / 2)
            return 0.55;
        return character == schema::HumanizeCharacter::drums ? 0.4 : 0.2; // drums: the backbeat is no weak beat
    }
    if (compound)
        return isMultipleOf (unit) ? -0.25 : -0.6;
    if (isMultipleOf (beat / 2.0))
        return -0.25;
    return isMultipleOf (beat / 3.0) ? -0.4 : -0.6;
}

std::vector<schema::Note> humanizedNotes (const std::vector<schema::Note>& notes, const std::set<std::string>& ids,
                                          const HumanizeSettings& settings, const HumanizePlace& place)
{
    if (!(settings.amount > 0.0) || ids.empty())
        return {};
    return Humanizer (notes, ids, settings, place).run();
}
} // namespace vibe::model
