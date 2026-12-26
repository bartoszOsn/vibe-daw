#include "vibe/model/Clips.h"

#include "vibe/model/AudioFiles.h"
#include "vibe/model/ClipEdits.h"
#include "vibe/model/ClipLoops.h"
#include "vibe/model/TrackColours.h"
#include "vibe/model/Tracks.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <tuple>

namespace vibe::model
{
namespace
{
juce::String toJuceString (std::string_view text)
{
    return juce::String::fromUTF8 (text.data(), static_cast<int> (text.size()));
}

/** The number in a note id "n<k>", or 0 if the id has another form. */
std::int64_t noteIdNumber (const juce::String& id)
{
    if (!id.startsWithChar ('n') || id.length() < 2 || !id.substring (1).containsOnly ("0123456789"))
        return 0;
    return id.substring (1).getLargeIntValue();
}

std::int64_t nextNoteNumber (tracktion::MidiClip& clip)
{
    // Never below 1 + the highest id in use, so a missing/stale counter cannot produce duplicates.
    std::int64_t next =
        std::max<std::int64_t> (1, static_cast<juce::int64> (clip.state.getProperty (nextNoteIdProperty(), 1)));
    for (const auto* note : clip.getSequence().getNotes())
        next = std::max (next, noteIdNumber (note->state.getProperty (noteIdProperty()).toString()) + 1);
    return next;
}

juce::String makeNoteId (std::int64_t number)
{
    return "n" + juce::String (number);
}

/** FNV-1a 64-bit over the canonical text of the sorted notes. */
std::string notesHash (const std::vector<schema::Note>& notes)
{
    std::uint64_t hash = 14695981039346656037ULL;
    const auto feed = [&hash] (const std::string& text)
    {
        for (const auto c : text)
        {
            hash ^= static_cast<unsigned char> (c);
            hash *= 1099511628211ULL;
        }
    };

    char buffer[128];
    for (const auto& note : notes)
    {
        feed (note.id);
        std::snprintf (buffer, sizeof (buffer), "|%lld|%.17g|%.17g|%lld;", static_cast<long long> (note.pitch),
                       note.start, note.length, static_cast<long long> (note.velocity));
        feed (buffer);
        if (note.muted)
            feed ("m;"); // only for muted notes, so hashes of unmuted notes are the same as before T-019
    }

    std::snprintf (buffer, sizeof (buffer), "%016llx", static_cast<unsigned long long> (hash));
    return buffer;
}
} // namespace

double roundBeats (double beats)
{
    constexpr double stepsPerBeat = 1.0e9;
    static_assert (stepsPerBeat * beatReportResolution == 1.0);
    const auto rounded = std::round (beats * stepsPerBeat) / stepsPerBeat;
    return rounded == 0.0 ? 0.0 : rounded; // no -0
}

const juce::Identifier& noteIdProperty()
{
    static const juce::Identifier property{"vibeNoteId"};
    return property;
}

const juce::Identifier& nextNoteIdProperty()
{
    static const juce::Identifier property{"vibeNextNoteId"};
    return property;
}

tracktion::MidiClip* findMidiClip (tracktion::Edit& edit, std::string_view clipId)
{
    const auto wanted = toJuceString (clipId);
    if (wanted.isEmpty())
        return nullptr;

    for (auto* track : arrangementTracks (edit))
        for (auto* clip : track->getClips())
            if (clip->itemID.toString() == wanted)
                return dynamic_cast<tracktion::MidiClip*> (clip);

    return nullptr;
}

tracktion::Clip* findClip (tracktion::Edit& edit, std::string_view clipId)
{
    const auto wanted = toJuceString (clipId);
    if (wanted.isEmpty())
        return nullptr;

    for (auto* track : arrangementTracks (edit))
        for (auto* clip : track->getClips())
            if (clip->itemID.toString() == wanted && (dynamic_cast<tracktion::MidiClip*> (clip) != nullptr ||
                                                      dynamic_cast<tracktion::WaveAudioClip*> (clip) != nullptr))
                return clip;

    return nullptr;
}

tracktion::AudioTrack* trackOf (tracktion::Clip& clip)
{
    return dynamic_cast<tracktion::AudioTrack*> (clip.getClipTrack());
}

std::optional<tracktion::TimePosition> songEnd (tracktion::Edit& edit)
{
    std::optional<tracktion::TimePosition> end;
    for (auto* track : arrangementTracks (edit))
        for (auto* clip : track->getClips())
            if (const auto clipEnd = clip->getPosition().getEnd(); !end || clipEnd > *end)
                end = clipEnd;
    return end;
}

tracktion::TimePosition beatsToTime (tracktion::Edit& edit, double beats)
{
    return edit.tempoSequence.toTime (tracktion::BeatPosition::fromBeats (beats));
}

BeatSpan clipSpan (tracktion::Clip& clip)
{
    auto& tempo = clip.edit.tempoSequence;
    const auto range = clip.getPosition().time;
    return {tempo.toBeats (range.getStart()).inBeats(), tempo.toBeats (range.getEnd()).inBeats()};
}

bool fitsInEdit (tracktion::Edit& edit, const BeatSpan& span)
{
    const auto end = beatsToTime (edit, span.end);
    return std::isfinite (end.inSeconds()) && end <= tracktion::Edit::getMaximumEditEnd();
}

tracktion::Clip* findOverlappingClip (tracktion::AudioTrack& track, const BeatSpan& span, const tracktion::Clip* ignore)
{
    for (auto* clip : track.getClips())
    {
        if (clip == ignore)
            continue;
        const auto other = clipSpan (*clip);
        if (span.start < other.end - clipOverlapTolerance && other.start < span.end - clipOverlapTolerance)
            return clip;
    }
    return nullptr;
}

int maxClipsPerTrack (tracktion::Edit& edit)
{
    return edit.engine.getEngineBehaviour().getEditLimits().maxClipsInTrack;
}

std::optional<std::string> clipNameProblem (const juce::String& name)
{
    if (name.trim().isEmpty())
        return "must not be empty or blank";
    if (name.length() > maxClipNameLength)
        return "must be at most " + std::to_string (maxClipNameLength) + " characters";
    return std::nullopt;
}

schema::Clip toSchemaClip (tracktion::MidiClip& clip)
{
    const auto span = clipSpan (clip);
    const auto notes = noteList (clip);

    schema::Clip result;
    result.id = clip.itemID.toString().toStdString();
    if (auto* track = trackOf (clip))
        result.trackId = track->itemID.toString().toStdString();
    result.kind = schema::ClipKind::midi;
    result.name = clip.getName().toStdString();
    result.start = roundBeats (span.start);
    result.length = roundBeats (span.end - span.start);
    result.noteCount = static_cast<std::int64_t> (notes.size());
    result.notesHash = notesHash (notes);
    result.color = clipColourString (clip);
    result.muted = clip.isMuted();
    result.loop = toSchemaLoop (clip);
    return result;
}

schema::Clip toSchemaClip (tracktion::Clip& clip)
{
    if (auto* audioClip = dynamic_cast<tracktion::WaveAudioClip*> (&clip))
        return toSchemaClip (*audioClip);
    return toSchemaClip (dynamic_cast<tracktion::MidiClip&> (clip)); // findClip() returns only these two kinds
}

std::vector<schema::Clip> clipList (tracktion::AudioTrack& track)
{
    std::vector<schema::Clip> result;
    for (auto* clip : track.getClips())
        if (auto* midiClip = dynamic_cast<tracktion::MidiClip*> (clip))
            result.push_back (toSchemaClip (*midiClip));
        else if (auto* audioClip = dynamic_cast<tracktion::WaveAudioClip*> (clip))
            result.push_back (toSchemaClip (*audioClip));

    std::sort (result.begin(), result.end(), [] (const schema::Clip& a, const schema::Clip& b)
               { return std::tie (a.start, a.id) < std::tie (b.start, b.id); });
    return result;
}

tracktion::MidiClip::Ptr insertMidiClip (tracktion::AudioTrack& track, const juce::String& name, const BeatSpan& span)
{
    auto& edit = track.edit;
    const tracktion::TimeRange range (beatsToTime (edit, span.start), beatsToTime (edit, span.end));
    auto clip = tracktion::insertMIDIClip (track, name, range);
    if (clip != nullptr)
        useTrackColour (*clip); // T-124
    return clip;
}

void moveClip (tracktion::Clip& clip, tracktion::AudioTrack& target, double startBeats)
{
    const tracktion::Clip::Ptr keepAlive (&clip);
    const auto span = clipSpan (clip);
    auto& edit = clip.edit;

    auto position = clip.getPosition();
    position.time = {beatsToTime (edit, startBeats), beatsToTime (edit, startBeats + (span.end - span.start))};
    clip.setPosition (position);

    if (clip.getClipTrack() != &target)
        target.addClip (keepAlive);
}

void resizeClip (tracktion::Clip& clip, double lengthBeats)
{
    const auto span = clipSpan (clip);
    auto position = clip.getPosition();
    position.time = position.time.withEnd (beatsToTime (clip.edit, span.start + lengthBeats));
    clip.setPosition (position);
}

std::vector<schema::Note> noteList (tracktion::MidiClip& clip)
{
    std::vector<schema::Note> result;
    for (const auto* note : clip.getSequence().getNotes())
    {
        schema::Note out;
        out.id = note->state.getProperty (noteIdProperty()).toString().toStdString();
        out.pitch = note->getNoteNumber();
        out.start = note->getStartBeat().inBeats();
        out.length = note->getLengthBeats().inBeats();
        out.velocity = std::max (1, note->getVelocity());
        out.muted = note->isMute();
        result.push_back (std::move (out));
    }

    std::sort (result.begin(), result.end(),
               [] (const schema::Note& a, const schema::Note& b)
               {
                   // The id only decides between notes at the same place: reading its number is slow (T-207).
                   const auto aPlace = std::tie (a.start, a.pitch);
                   const auto bPlace = std::tie (b.start, b.pitch);
                   if (aPlace < bPlace || bPlace < aPlace)
                       return aPlace < bPlace;
                   const auto aNumber = noteIdNumber (toJuceString (a.id));
                   const auto bNumber = noteIdNumber (toJuceString (b.id));
                   return std::tie (aNumber, a.id) < std::tie (bNumber, b.id);
               });
    return result;
}

tracktion::MidiNote* findNote (tracktion::MidiClip& clip, std::string_view noteId)
{
    const auto wanted = toJuceString (noteId);
    if (wanted.isEmpty())
        return nullptr;

    for (auto* note : clip.getSequence().getNotes())
        if (note->state.getProperty (noteIdProperty()).toString() == wanted)
            return note;

    return nullptr;
}

std::vector<std::string> addNotes (tracktion::MidiClip& clip, const std::vector<schema::NoteInput>& notes)
{
    std::vector<std::string> ids;
    if (notes.empty())
        return ids;

    auto* undoManager = &clip.edit.getUndoManager();
    auto& sequence = clip.getSequence();
    auto number = nextNoteNumber (clip);

    for (const auto& input : notes)
    {
        const auto id = makeNoteId (number++);
        const auto velocity = input.velocity ? static_cast<int> (*input.velocity) : defaultNoteVelocity;

        // Build the complete note state (incl. its id) so adding it is a single undoable action.
        juce::ValueTree state (tracktion::IDs::NOTE);
        state.setProperty (tracktion::IDs::p, static_cast<int> (input.pitch), nullptr);
        state.setProperty (tracktion::IDs::b, input.start, nullptr);
        state.setProperty (tracktion::IDs::l, input.length, nullptr);
        state.setProperty (tracktion::IDs::v, velocity, nullptr);
        state.setProperty (tracktion::IDs::c, 0, nullptr);
        if (input.muted.value_or (false))
            state.setProperty (tracktion::IDs::m, true, nullptr);
        state.setProperty (noteIdProperty(), id, nullptr);

        sequence.addNote (tracktion::MidiNote (state), undoManager);
        ids.push_back (id.toStdString());
    }

    clip.state.setProperty (nextNoteIdProperty(), static_cast<juce::int64> (number), undoManager);
    return ids;
}

std::vector<std::string> splitNotes (tracktion::MidiClip& clip, const std::vector<tracktion::MidiNote*>& notes,
                                     double beat)
{
    std::vector<std::string> ids;
    if (notes.empty())
        return ids;

    auto* undoManager = &clip.edit.getUndoManager();
    auto number = nextNoteNumber (clip);

    std::vector<juce::ValueTree> rests;
    for (auto* note : notes)
    {
        const auto id = makeNoteId (number++);
        const auto start = note->getStartBeat().inBeats();
        const auto end = start + note->getLengthBeats().inBeats();
        auto rest = tracktion::MidiNote::createNote (*note, tracktion::BeatPosition::fromBeats (beat),
                                                     tracktion::BeatDuration::fromBeats (end - beat));
        rest.setProperty (noteIdProperty(), id, nullptr);
        rests.push_back (std::move (rest));
        ids.push_back (id.toStdString());
        note->setStartAndLength (note->getStartBeat(), tracktion::BeatDuration::fromBeats (beat - start), undoManager);
    }
    for (const auto& rest : rests)
        clip.getSequence().addNote (tracktion::MidiNote (rest), undoManager);

    clip.state.setProperty (nextNoteIdProperty(), static_cast<juce::int64> (number), undoManager);
    return ids;
}

void sortClipsLikeTracktion (tracktion::Edit& edit, juce::UndoManager* undoManager)
{
    // Mirrors tracktion::ClipOwner::ClipList::sortClips (tracktion_ClipOwner.cpp, Tracktion v3.2.0), which is
    // private to that file and runs from an AsyncUpdater after a clip is added or its start/length changes.
    struct Sorter
    {
        static int getPriority (const juce::Identifier& type)
        {
            namespace IDs = tracktion::IDs;
            if (type == IDs::AUTOMATIONTRACK)
                return 0;
            if (tracktion::Clip::isClipState (type))
                return 1;
            if (type == IDs::PLUGIN)
                return 2;
            if (type == IDs::OUTPUTDEVICES)
                return 3;
            if (type == IDs::LFOS)
                return 4;
            return -1;
        }

        int compareElements (const juce::ValueTree& first, const juce::ValueTree& second) const noexcept
        {
            if (const auto priority = getPriority (first.getType()) - getPriority (second.getType()); priority != 0)
                return priority;

            if (tracktion::Clip::isClipState (first) && tracktion::Clip::isClipState (second))
            {
                const double t1 = first[tracktion::IDs::start];
                const double t2 = second[tracktion::IDs::start];
                return t1 < t2 ? -1 : (t2 < t1 ? 1 : 0);
            }
            return 0;
        }
    };

    Sorter sorter;
    for (auto* track : tracktion::getClipTracks (edit))
        track->state.sort (sorter, undoManager, true);
}

void assignMissingNoteIds (tracktion::Edit& edit)
{
    for (auto* track : arrangementTracks (edit))
    {
        for (auto* clip : track->getClips())
        {
            auto* midiClip = dynamic_cast<tracktion::MidiClip*> (clip);
            if (midiClip == nullptr)
                continue;

            auto number = nextNoteNumber (*midiClip);
            bool assigned = false;
            for (auto* note : midiClip->getSequence().getNotes())
            {
                if (note->state.getProperty (noteIdProperty()).toString().isNotEmpty())
                    continue;
                note->state.setProperty (noteIdProperty(), makeNoteId (number++), nullptr);
                assigned = true;
            }
            if (assigned)
                midiClip->state.setProperty (nextNoteIdProperty(), static_cast<juce::int64> (number), nullptr);
        }
    }
}
} // namespace vibe::model
