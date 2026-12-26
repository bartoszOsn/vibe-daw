#include "vibe/model/ClipEdits.h"

#include "vibe/model/Clips.h"

#include <map>
#include <string>
#include <vector>

namespace vibe::model
{
namespace
{
juce::ValueTree sequenceOf (juce::ValueTree& clipState)
{
    return clipState.getChildWithName (tracktion::IDs::SEQUENCE);
}

juce::String makeNoteId (std::int64_t number)
{
    return "n" + juce::String (number);
}

/** Inserts `state` (a detached copy of a MIDI clip state) on `track` at [startTime, endTime) and gives it the
    colour of `colourSource` (Tracktion recolours a clip whose colour equals the default on insertion). */
tracktion::MidiClip::Ptr insertCopy (juce::ValueTree state, tracktion::AudioTrack& track,
                                     const tracktion::Clip& colourSource, tracktion::TimePosition startTime,
                                     tracktion::TimePosition endTime, tracktion::TimeDuration offset)
{
    auto& edit = track.edit;
    // New ids for everything inside the copy (e.g. clip plugins); insertClipWithState then gives the clip its id.
    tracktion::EditItemID::remapIDs (state, nullptr, edit);

    const tracktion::ClipPosition position{{startTime, endTime}, offset};
    auto* inserted =
        tracktion::insertClipWithState (track, state, colourSource.getName(), tracktion::TrackItem::Type::midi,
                                        position, tracktion::DeleteExistingClips::no, false);
    tracktion::MidiClip::Ptr clip (dynamic_cast<tracktion::MidiClip*> (inserted));
    if (clip != nullptr)
        clip->setColour (colourSource.getColour());
    return clip;
}
/** A detached copy of the clip's state whose notes have the ids n1, n2, ... in notes.list order. */
juce::ValueTree stateWithNewNoteIds (tracktion::MidiClip& source)
{
    std::map<juce::String, juce::String> newIds;
    std::int64_t number = 1;
    for (const auto& note : noteList (source))
        newIds[juce::String::fromUTF8 (note.id.c_str())] = makeNoteId (number++);

    auto state = source.state.createCopy();
    auto sequence = sequenceOf (state);
    for (auto child : sequence)
    {
        if (!child.hasType (tracktion::IDs::NOTE))
            continue;
        const auto found = newIds.find (child.getProperty (noteIdProperty()).toString());
        if (found != newIds.end())
            child.setProperty (noteIdProperty(), found->second, nullptr);
    }
    state.setProperty (nextNoteIdProperty(), static_cast<juce::int64> (number), nullptr);
    return state;
}
} // namespace

std::string clipColourString (const tracktion::Clip& clip)
{
    return ("#" + clip.getColour().toDisplayString (false)).toStdString();
}

std::optional<juce::Colour> parseClipColour (std::string_view text)
{
    if (text.size() != 7 || text[0] != '#')
        return std::nullopt;

    // Parse the raw bytes (no juce::String: it expects ASCII and asserts on input such as "#\xc3\xa9...").
    juce::uint32 rgb = 0;
    for (const auto c : text.substr (1))
    {
        juce::uint32 digit = 0;
        if (c >= '0' && c <= '9')
            digit = static_cast<juce::uint32> (c - '0');
        else if (c >= 'a' && c <= 'f')
            digit = static_cast<juce::uint32> (c - 'a' + 10);
        else if (c >= 'A' && c <= 'F')
            digit = static_cast<juce::uint32> (c - 'A' + 10);
        else
            return std::nullopt;
        rgb = (rgb << 4) | digit;
    }

    return juce::Colour (0xff000000u | rgb);
}

tracktion::MidiClip::Ptr duplicateMidiClip (tracktion::MidiClip& source, tracktion::AudioTrack& target,
                                            double startBeats)
{
    auto& edit = source.edit;
    const auto span = clipSpan (source);

    return insertCopy (stateWithNewNoteIds (source), target, source, beatsToTime (edit, startBeats),
                       beatsToTime (edit, startBeats + (span.end - span.start)), source.getPosition().getOffset());
}

tracktion::MidiClip::Ptr splitMidiClip (tracktion::MidiClip& clip, double beat)
{
    auto& edit = clip.edit;
    auto* undoManager = &edit.getUndoManager();
    auto* track = trackOf (clip);
    if (track == nullptr)
        return {};

    if (clip.isLooping())
    {
        // Both parts loop the same notes; the second one goes on where the first stops (T-120).
        const auto original = clip.getPosition();
        const auto splitTime = beatsToTime (edit, beat);
        auto state = stateWithNewNoteIds (clip);
        auto position = original;
        position.time = position.time.withEnd (splitTime);
        clip.setPosition (position);
        return insertCopy (state, *track, clip, splitTime, original.getEnd(),
                           original.getOffset() + (splitTime - original.getStart()));
    }

    // Split point in note coordinates (beats from the clip's content start). The subtraction is inexact for
    // non-dyadic positions (8.3 - 8 != 0.3), so notes are classified with a tolerance: a note starting within
    // splitTolerance of the split moves (rebased to 0), a note ending within it stays whole in the first part.
    constexpr double splitTolerance = clipOverlapTolerance;
    const auto splitInNotes = beat - roundBeats (clipSpan (clip).start) + clip.getOffsetInBeats().inBeats();
    const auto originalEnd = clip.getPosition().getEnd();

    // The second part: the clip's state without any sequence events, plus the notes that move, rebased.
    auto state = clip.state.createCopy();
    auto sequence = sequenceOf (state);
    sequence.removeAllChildren (nullptr);

    std::vector<juce::ValueTree> moved;
    std::vector<tracktion::MidiNote*> crossing;
    std::int64_t number = 1;
    for (const auto& listed : noteList (clip))
    {
        auto* note = findNote (clip, listed.id);
        if (note == nullptr)
            continue;

        if (listed.start >= splitInNotes - splitTolerance)
        {
            const auto rebased = listed.start - splitInNotes;
            auto copy = note->state.createCopy();
            copy.setProperty (tracktion::IDs::b, rebased < splitTolerance ? 0.0 : rebased, nullptr);
            copy.setProperty (noteIdProperty(), makeNoteId (number++), nullptr);
            sequence.appendChild (copy, nullptr);
            moved.push_back (note->state);
        }
        else if (listed.start + listed.length > splitInNotes + splitTolerance)
        {
            crossing.push_back (note);
        }
    }
    state.setProperty (nextNoteIdProperty(), static_cast<juce::int64> (number), nullptr);

    // The first part (the original clip) loses the moved notes, crossing notes end at the split.
    auto& sequenceState = clip.getSequence().state;
    for (auto& noteState : moved)
        sequenceState.removeChild (noteState, undoManager);
    for (auto* note : crossing)
        note->setStartAndLength (note->getStartBeat(),
                                 tracktion::BeatDuration::fromBeats (splitInNotes - note->getStartBeat().inBeats()),
                                 undoManager);

    const auto splitTime = beatsToTime (edit, beat);
    auto position = clip.getPosition();
    position.time = position.time.withEnd (splitTime);
    clip.setPosition (position);

    return insertCopy (state, *track, clip, splitTime, originalEnd, {});
}

std::vector<std::string> setMidiClipStart (tracktion::MidiClip& clip, double startBeats)
{
    auto* undoManager = &clip.edit.getUndoManager();
    // The change in note coordinates. Notes are classified with the same tolerance as in splitMidiClip: a note
    // starting within it of the new start is kept (at 0), and rebased starts are rounded like reported beats, so
    // extending and trimming back restores the original note starts exactly.
    constexpr double tolerance = clipOverlapTolerance;
    const auto delta = startBeats - roundBeats (clipSpan (clip).start);

    std::vector<std::string> removedIds;
    std::vector<juce::ValueTree> removed;
    std::vector<std::pair<tracktion::MidiNote*, double>> shifted;
    for (const auto& listed : noteList (clip))
    {
        auto* note = findNote (clip, listed.id);
        if (note == nullptr)
            continue;
        if (listed.start < delta - tolerance)
        {
            removedIds.push_back (listed.id);
            removed.push_back (note->state);
            continue;
        }
        const auto rebased = roundBeats (listed.start - delta);
        shifted.emplace_back (note, rebased < tolerance ? 0.0 : rebased);
    }

    for (const auto& [note, start] : shifted)
        if (start != note->getStartBeat().inBeats())
            note->setStartAndLength (tracktion::BeatPosition::fromBeats (start), note->getLengthBeats(), undoManager);
    auto& sequenceState = clip.getSequence().state;
    for (auto& state : removed)
        sequenceState.removeChild (state, undoManager);

    auto position = clip.getPosition();
    position.time = position.time.withStart (beatsToTime (clip.edit, startBeats));
    clip.setPosition (position);
    return removedIds;
}
} // namespace vibe::model
