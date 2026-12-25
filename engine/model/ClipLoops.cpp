#include "vibe/model/ClipLoops.h"

#include "vibe/model/AudioClipEdits.h"
#include "vibe/model/ClipWarp.h"
#include "vibe/model/Clips.h"
#include "vibe/model/Tracks.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace vibe::model
{
namespace
{
/** `beats` wrapped into [0, length); a value within the report resolution of a loop boundary counts as on it, so
    seconds <-> beats conversions never turn 0 into almost a whole repeat. */
double wrapIntoLoop (double beats, double length)
{
    auto wrapped = std::fmod (beats, length);
    if (wrapped < 0.0)
        wrapped += length;
    return wrapped < beatReportResolution || length - wrapped < beatReportResolution ? 0.0 : wrapped;
}

juce::UndoManager* undoManagerOf (tracktion::Clip& clip)
{
    return &clip.edit.getUndoManager();
}

void writeOffset (tracktion::Clip& clip, double offsetBeats)
{
    auto position = clip.getPosition();
    position.offset = tracktion::TimeDuration::fromSeconds (offsetBeats / beatsPerSecondAt (clip));
    clip.setPosition (position);
}

/** The loop region of an audio clip that plays at its natural speed, in seconds of its file. */
void writeAudioLoop (tracktion::WaveAudioClip& clip, double startSeconds, double lengthSeconds)
{
    // Written to the state directly: setLoopRange() clamps to the file, but a loop may reach past its end (silence).
    clip.state.setProperty (tracktion::IDs::loopStart, startSeconds, undoManagerOf (clip));
    clip.state.setProperty (tracktion::IDs::loopLength, lengthSeconds, undoManagerOf (clip));
}

/** Makes content position `contentStart` the notes' new beat 0 (see removeClipLoop()). */
std::vector<std::string> rebaseNotes (tracktion::MidiClip& clip, double contentStart)
{
    std::vector<std::string> removedIds;
    if (contentStart == 0.0)
        return removedIds;

    auto* undoManager = undoManagerOf (clip);
    auto& sequence = clip.getSequence().state;
    for (const auto& listed : noteList (clip))
    {
        auto* note = findNote (clip, listed.id);
        if (note == nullptr)
            continue;

        const auto start = roundBeats (listed.start - contentStart);
        if (start > -clipOverlapTolerance)
        {
            note->setStartAndLength (tracktion::BeatPosition::fromBeats (std::max (0.0, start)), note->getLengthBeats(),
                                     undoManager);
        }
        else if (const auto rest = roundBeats (start + listed.length); rest > clipOverlapTolerance)
        {
            note->setStartAndLength (tracktion::BeatPosition(), tracktion::BeatDuration::fromBeats (rest), undoManager);
        }
        else
        {
            removedIds.push_back (listed.id);
            sequence.removeChild (note->state, undoManager);
        }
    }
    return removedIds;
}
} // namespace

std::optional<ClipLoop> clipLoop (tracktion::Clip& clip)
{
    if (!clip.isLooping())
        return std::nullopt;

    ClipLoop loop;
    loop.start = clip.getLoopStartBeats().inBeats();
    loop.length = clip.getLoopLengthBeats().inBeats();
    loop.offset = wrapIntoLoop (clip.getPosition().getOffset().inSeconds() * beatsPerSecondAt (clip), loop.length);
    return loop;
}

std::optional<schema::ClipLoop> toSchemaLoop (tracktion::Clip& clip)
{
    const auto loop = clipLoop (clip);
    if (!loop)
        return std::nullopt;

    schema::ClipLoop result;
    result.start = roundBeats (loop->start);
    result.length = roundBeats (loop->length);
    result.offset = roundBeats (loop->offset);
    return result;
}

double contentAtClipStart (tracktion::Clip& clip)
{
    if (const auto loop = clipLoop (clip))
        return loop->start + loop->offset;
    return clip.getPosition().getOffset().inSeconds() * beatsPerSecondAt (clip);
}

double playedNotesEnd (tracktion::MidiClip& clip)
{
    if (const auto loop = clipLoop (clip))
        return roundBeats (loop->start + loop->length);
    const auto span = clipSpan (clip);
    return roundBeats (span.end - span.start);
}

double noteGridOrigin (tracktion::MidiClip& clip)
{
    const auto clipStart = roundBeats (clipSpan (clip).start);
    const auto loop = clipLoop (clip);
    if (!loop)
        return clipStart;
    auto repeatStart = clipStart - loop->offset;
    if (repeatStart < -clipOverlapTolerance)
        repeatStart += loop->length; // offset < length, so this one begins in the song
    return repeatStart - loop->start;
}

void setClipLoop (tracktion::Clip& clip, double startBeats, double lengthBeats)
{
    const auto offset = wrapIntoLoop (contentAtClipStart (clip) - startBeats, lengthBeats);

    if (auto* audioClip = dynamic_cast<tracktion::WaveAudioClip*> (&clip))
    {
        const auto beatsPerSecond = beatsPerSecondAt (clip);
        writeAudioLoop (*audioClip, startBeats / beatsPerSecond, lengthBeats / beatsPerSecond);
    }
    else
    {
        clip.state.setProperty (tracktion::IDs::loopStartBeats, startBeats, undoManagerOf (clip));
        clip.state.setProperty (tracktion::IDs::loopLengthBeats, lengthBeats, undoManagerOf (clip));
    }
    writeOffset (clip, offset);
}

std::vector<std::string> removeClipLoop (tracktion::Clip& clip)
{
    const auto loop = clipLoop (clip);
    if (!loop)
        return {};

    const auto span = clipSpan (clip);
    auto* audioClip = dynamic_cast<tracktion::WaveAudioClip*> (&clip);
    std::optional<double> sourceBeats;
    if (audioClip != nullptr)
        if (const auto seconds = sourceLengthSeconds (*audioClip))
            sourceBeats = *seconds * beatsPerSecondAt (clip);

    /** Beats of content from `contentStart` that keep sounding. */
    const auto playable = [&] (double contentStart)
    {
        const auto loopEnd = loop->start + loop->length;
        return (sourceBeats ? std::min (*sourceBeats, loopEnd) : loopEnd) - contentStart;
    };

    auto contentStart = loop->start + loop->offset;
    if (!(playable (contentStart) > minClipLengthBeats))
        contentStart = loop->start;
    const auto length = std::min (span.end - span.start, std::max (minClipLengthBeats, playable (contentStart)));

    auto position = clip.getPosition();
    if (length < span.end - span.start)
        position.time = position.time.withEnd (beatsToTime (clip.edit, span.start + length));

    auto* undoManager = undoManagerOf (clip);
    std::vector<std::string> removedNoteIds;
    if (audioClip != nullptr)
    {
        position.offset = tracktion::TimeDuration::fromSeconds (contentStart / beatsPerSecondAt (clip));
        clip.state.removeProperty (tracktion::IDs::loopStart, undoManager);
        clip.state.removeProperty (tracktion::IDs::loopLength, undoManager);
    }
    else
    {
        position.offset = {};
        clip.state.removeProperty (tracktion::IDs::loopStartBeats, undoManager);
        clip.state.removeProperty (tracktion::IDs::loopLengthBeats, undoManager);
        removedNoteIds = rebaseNotes (dynamic_cast<tracktion::MidiClip&> (clip), contentStart);
    }
    clip.setPosition (position);
    return removedNoteIds;
}

void setLoopedClipStart (tracktion::Clip& clip, double startBeats)
{
    const auto loop = clipLoop (clip);
    if (!loop)
        return;

    const auto delta = startBeats - clipSpan (clip).start;
    auto position = clip.getPosition();
    position.time = position.time.withStart (beatsToTime (clip.edit, startBeats));
    position.offset = tracktion::TimeDuration::fromSeconds (wrapIntoLoop (loop->offset + delta, loop->length) /
                                                            beatsPerSecondAt (clip));
    clip.setPosition (position);
}

std::vector<StoredClipLoop> storedClipLoops (tracktion::Edit& edit)
{
    std::vector<StoredClipLoop> result;
    for (auto* track : arrangementTracks (edit))
        for (auto* clip : track->getClips())
            if (const auto loop = clipLoop (*clip); loop && !warpSourceBpm (*clip)) // warped: storedWarpedClips()
            {
                const auto span = clipSpan (*clip);
                result.push_back ({clip, span.start, span.end, *loop, beatsPerSecondAt (*clip)});
            }
    return result;
}

void restoreClipLoops (const std::vector<StoredClipLoop>& loops)
{
    for (const auto& stored : loops)
    {
        auto& clip = *stored.clip;
        const auto start = beatsToTime (clip.edit, stored.clipStart);
        const auto beatsPerSecond = clip.edit.tempoSequence.getBeatsPerSecondAt (start);
        if (beatsPerSecond == stored.beatsPerSecond) // e.g. a time signature change
            continue;

        // The loop start of an audio clip stays where it is in the file; MIDI loops are stored in beats already.
        if (auto* audioClip = dynamic_cast<tracktion::WaveAudioClip*> (&clip);
            audioClip != nullptr && !audioClip->beatBasedLooping())
            audioClip->state.setProperty (tracktion::IDs::loopLength, stored.loop.length / beatsPerSecond,
                                          undoManagerOf (clip));
        clip.setPosition ({{start, beatsToTime (clip.edit, stored.clipEnd)},
                           tracktion::TimeDuration::fromSeconds (stored.loop.offset / beatsPerSecond)});
    }
}
} // namespace vibe::model
