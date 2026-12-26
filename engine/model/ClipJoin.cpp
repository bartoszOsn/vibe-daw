#include "vibe/model/ClipJoin.h"

#include "vibe/Paths.h"
#include "vibe/model/ClipLoops.h"
#include "vibe/model/ClipWarp.h"
#include "vibe/model/Clips.h"
#include "vibe/model/Project.h"
#include "vibe/model/ProjectFile.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <set>
#include <utility>

namespace vibe::model
{
namespace
{
namespace IDs = tracktion::IDs;

/** Tracktion does not play notes up to this length (MidiList, addToSequence()), in beats. */
constexpr double shortestHeardNote = 0.00001;

/** A note of a clip or of one repeat. */
struct PlacedNote
{
    juce::ValueTree state; ///< of the original
    double start = 0.0;    ///< beats
    double end = 0.0;
    int pitch = 0;
    bool muted = false;
    std::size_t clip = 0;
};

bool isTooShort (const PlacedNote& note)
{
    return note.end - note.start <= shortestHeardNote;
}

PlacedNote placed (const tracktion::MidiNote& note, double origin)
{
    PlacedNote result;
    result.state = note.state;
    result.start = note.getStartBeat().inBeats() - origin;
    result.end = result.start + note.getLengthBeats().inBeats();
    result.pitch = note.getNoteNumber();
    result.muted = note.isMute();
    return result;
}

/** What one repeat of a looped clip plays, positions from the loop start: as VibeRepeatedMidi (cmake/patches). */
std::vector<PlacedNote> notesOfRepeat (tracktion::MidiClip& clip, const ClipLoop& loop)
{
    std::vector<PlacedNote> all;
    for (const auto* note : clip.getSequence().getNotes()) // by start
    {
        auto next = placed (*note, loop.start);
        next.start = std::max (0.0, next.start);
        next.end = std::min (loop.length, next.end);
        if (!isTooShort (next))
            all.push_back (std::move (next));
    }

    std::vector<PlacedNote> result;
    for (std::size_t i = 0; i < all.size(); ++i)
    {
        const auto& note = all[i];
        // Of several notes that start together only the last one sounds. In a clip without a loop a muted note would
        // take the end of the one it overlaps away, which a looped clip does not do.
        const bool covered = std::any_of (all.begin(), all.end(),
                                          [&] (const PlacedNote& other)
                                          {
                                              if (&other == &note || other.muted || other.pitch != note.pitch)
                                                  return false;
                                              if (note.muted)
                                                  return other.start < note.end && note.start < other.end;
                                              return &other > &note && other.start <= note.start;
                                          });
        if (!covered)
            result.push_back (note);
    }
    return result;
}

/** Adds what `clip` plays, cut at its end, positions from its start. False if that makes more than `maxNotes`. */
bool addHeardNotes (tracktion::MidiClip& clip, std::vector<PlacedNote>& notes, std::size_t maxNotes)
{
    const auto span = clipSpan (clip);
    const auto length = span.end - span.start;
    const auto add = [&] (PlacedNote note, double origin)
    {
        note.start += origin;
        note.end = std::min (note.end + origin, length);
        // One that began before the clip start is silent, in a loop until the loop comes round to it (ADR T-120-1).
        if (note.start < -clipOverlapTolerance || isTooShort (note))
            return true;
        note.start = std::max (0.0, note.start);
        if (notes.size() >= maxNotes)
            return false;
        notes.push_back (std::move (note));
        return true;
    };

    const auto loop = clipLoop (clip);
    if (!loop)
    {
        const auto origin = contentAtClipStart (clip);
        for (const auto* note : clip.getSequence().getNotes())
            if (!add (placed (*note, origin), 0.0))
                return false;
        return true;
    }

    const auto repeat = notesOfRepeat (clip, *loop);
    if (repeat.empty())
        return true;
    for (std::int64_t n = 0;; ++n)
    {
        const auto origin = static_cast<double> (n) * loop->length - loop->offset;
        if (origin >= length)
            return true;
        for (const auto& note : repeat) // each whole repeat adds at least one, so the limit ends this
            if (!add (note, origin))
                return false;
    }
}

/** Overlapping clips are rare (audio only, or a foreign project). In one clip a note takes the end of an earlier one of
    its pitch away, so notes of different clips must not overlap. Expects them by start. */
void separateClips (std::vector<PlacedNote>& notes)
{
    std::map<int, std::size_t> sounding; // by pitch
    std::vector<bool> dropped (notes.size(), false);
    for (std::size_t i = 0; i < notes.size(); ++i)
    {
        const auto& note = notes[i];
        const auto last = sounding.find (note.pitch);
        if (last != sounding.end())
            if (auto& earlier = notes[last->second]; earlier.clip != note.clip && earlier.end > note.start)
            {
                if (note.muted)
                    dropped[i] = true;
                else
                {
                    earlier.end = note.start;
                    dropped[last->second] = dropped[last->second] || isTooShort (earlier);
                }
            }
        if (!note.muted)
            sounding[note.pitch] = i;
    }
    std::size_t index = 0;
    std::erase_if (notes, [&] (const PlacedNote&) { return dropped[index++]; });
}

/** Removes `clips` and puts one with `state` in their place. */
tracktion::Clip::Ptr replaceClips (const std::vector<tracktion::Clip::Ptr>& clips, juce::ValueTree state,
                                   tracktion::TrackItem::Type type, tracktion::TimeDuration offset)
{
    const auto& first = clips.front();
    auto* const track = trackOf (*first);
    if (track == nullptr)
        return {};
    const auto range = joinedRange (clips);
    const auto name = first->getName();
    const auto colour = first->getColour();
    const bool muted = areAllMuted (clips);

    for (const auto& clip : clips)
        clip->removeFromParent();

    state.setProperty (IDs::mute, muted, nullptr);
    tracktion::EditItemID::remapIDs (state, nullptr, track->edit);
    const tracktion::Clip::Ptr joined = tracktion::insertClipWithState (*track, state, name, type, {range, offset},
                                                                        tracktion::DeleteExistingClips::no, false);
    if (joined != nullptr)
        joined->setColour (colour); // Tracktion recolours a clip that has the default colour
    return joined;
}

/** True if two audio clips differ only in where they are and in what a join takes from the first or the last one. */
bool haveSameSettings (const juce::ValueTree& a, const juce::ValueTree& b)
{
    static const std::set<juce::Identifier> ofThePlace{IDs::id,     IDs::name,    IDs::colour, IDs::start,
                                                       IDs::length, IDs::offset,  IDs::fadeIn, IDs::fadeOut,
                                                       IDs::sync,   IDs::groupID, IDs::linkID};
    // Not stored until it is changed for the first time. For any other property a missing one counts as different.
    static const std::set<juce::Identifier> zeroIfMissing{IDs::mute, IDs::gain};
    const auto matches = [] (const juce::ValueTree& one, const juce::ValueTree& other)
    {
        for (int i = 0; i < one.getNumProperties(); ++i)
        {
            const auto property = one.getPropertyName (i);
            if (ofThePlace.count (property) != 0)
                continue;
            if (!other.hasProperty (property) && zeroIfMissing.count (property) == 0)
                return false;
            if (one.getProperty (property) != other.getProperty (property, 0))
                return false;
        }
        return true;
    };
    if (!matches (a, b) || !matches (b, a) || a.getNumChildren() != b.getNumChildren())
        return false;
    for (int i = 0; i < a.getNumChildren(); ++i)
        if (!a.getChild (i).isEquivalentTo (b.getChild (i)))
            return false;
    return true;
}

constexpr const char* renderFilePrefix = "join-";

juce::String ownRenderFilePrefix()
{
    return renderFilePrefix + juce::String (vibe::currentProcessId()) + "-";
}
} // namespace

bool isJoinRenderFile (const juce::File& file)
{
    const auto name = file.getFileName();
    const juce::String prefix (renderFilePrefix), suffix (".wav");
    if (!name.startsWith (prefix) || !name.endsWith (suffix))
        return false;
    const auto id = name.substring (prefix.length(), name.length() - suffix.length());
    const auto process = id.upToFirstOccurrenceOf ("-", false, false);
    const auto uuid = id.fromFirstOccurrenceOf ("-", false, false);
    return process.isNotEmpty() && process.containsOnly ("0123456789") && uuid.length() == 32 &&
           uuid.containsOnly ("0123456789abcdef");
}

JoinRenderFile::JoinRenderFile (const juce::File& audioFolder)
    : file (audioFolder.getChildFile (ownRenderFilePrefix() + juce::Uuid().toString() + ".wav"))
    , lock (std::make_unique<juce::InterProcessLock> (file.getFileName()))
{
    lock->enter (0);
}

JoinRenderFile::~JoinRenderFile()
{
    file.deleteFile();
    lock.reset();
    vibe::deleteLockFile (file.getFileName());
}

void deleteAbandonedJoinFiles (const juce::File& audioFolder)
{
    const auto own = ownRenderFilePrefix();
    for (const auto& file :
         audioFolder.findChildFiles (juce::File::findFiles, false, juce::String (renderFilePrefix) + "*.wav"))
        // Only names that a join makes: the lock does not protect a file of the user on Windows, where it can be taken
        // for any name. Probing a lock of this process would release it (POSIX). False: in use, or that cannot be told;
        // the file stays.
        if (isJoinRenderFile (file) && !file.getFileName().startsWith (own))
            juce::ignoreUnused (vibe::runWithAbandonedLock (file.getFileName(), [&file] { file.deleteFile(); }));
}

void deleteAbandonedJoinFilesOfUnsavedProjects()
{
    for (const auto& folder : vibe::temporaryDirectory().findChildFiles (
             juce::File::findDirectories, false, juce::String (Project::stagingFolderPrefix) + "*"))
        deleteAbandonedJoinFiles (folder.getChildFile (projectFiles::audioFolderName));
}

std::vector<tracktion::Clip::Ptr> inSongOrder (std::vector<tracktion::Clip::Ptr> clips)
{
    std::sort (clips.begin(), clips.end(),
               [] (const auto& a, const auto& b)
               {
                   const auto aStart = a->getPosition().getStart(), bStart = b->getPosition().getStart();
                   return aStart != bStart ? aStart < bStart : a->itemID < b->itemID;
               });
    return clips;
}

tracktion::TimeRange joinedRange (const std::vector<tracktion::Clip::Ptr>& clips)
{
    auto range = clips.front()->getPosition().time;
    for (const auto& clip : clips)
        range = range.getUnionWith (clip->getPosition().time);
    return range;
}

bool areAllMuted (const std::vector<tracktion::Clip::Ptr>& clips)
{
    return std::all_of (clips.begin(), clips.end(), [] (const auto& clip) { return clip->isMuted(); });
}

std::optional<std::vector<juce::ValueTree>> joinedNotes (const std::vector<tracktion::Clip::Ptr>& clips,
                                                         std::size_t maxNotes)
{
    const auto joinedStart = clipSpan (*clips.front()).start;
    const bool allMuted = areAllMuted (clips);

    std::vector<PlacedNote> notes;
    for (std::size_t index = 0; index < clips.size(); ++index)
    {
        auto& clip = dynamic_cast<tracktion::MidiClip&> (*clips[index]);
        if (clip.isMuted() && !allMuted)
            continue;
        const auto before = notes.size();
        if (!addHeardNotes (clip, notes, maxNotes))
            return std::nullopt;
        const auto shift = clipSpan (clip).start - joinedStart;
        for (auto i = before; i < notes.size(); ++i)
        {
            notes[i].clip = index;
            notes[i].start = roundBeats (shift + notes[i].start);
            notes[i].end = roundBeats (shift + notes[i].end);
        }
    }

    std::stable_sort (notes.begin(), notes.end(), [] (const PlacedNote& a, const PlacedNote& b)
                      { return a.start != b.start ? a.start < b.start : a.pitch < b.pitch; });
    separateClips (notes);

    std::vector<juce::ValueTree> result;
    result.reserve (notes.size());
    for (const auto& note : notes)
    {
        // The sum must not round to a place after the end, where the next note of this pitch can begin.
        auto length = note.end - note.start;
        while (note.start + length > note.end)
            length = std::nextafter (length, 0.0);
        auto state = note.state.createCopy();
        state.setProperty (IDs::b, note.start, nullptr);
        state.setProperty (IDs::l, length, nullptr);
        state.setProperty (noteIdProperty(), "n" + juce::String (static_cast<juce::int64> (result.size() + 1)),
                           nullptr);
        result.push_back (std::move (state));
    }
    return result;
}

tracktion::Clip::Ptr replaceWithMidiClip (const std::vector<tracktion::Clip::Ptr>& clips,
                                          const std::vector<juce::ValueTree>& notes)
{
    auto state = clips.front()->state.createCopy();
    state.removeProperty (IDs::loopStartBeats, nullptr);
    state.removeProperty (IDs::loopLengthBeats, nullptr);
    auto sequence = state.getChildWithName (IDs::SEQUENCE);
    sequence.removeAllChildren (nullptr);
    for (const auto& note : notes)
        sequence.appendChild (note, nullptr);
    state.setProperty (nextNoteIdProperty(), static_cast<juce::int64> (notes.size() + 1), nullptr);
    return replaceClips (clips, state, tracktion::TrackItem::Type::midi, {});
}

bool isSeamless (const std::vector<tracktion::Clip::Ptr>& clips)
{
    // Far below a sample, far above the rounding of a position in a long song.
    constexpr double tolerance = 1.0e-8;
    const auto isSame = [] (tracktion::TimeDuration difference)
    { return std::abs (difference.inSeconds()) < tolerance; };

    for (std::size_t i = 1; i < clips.size(); ++i)
    {
        const auto& before = dynamic_cast<tracktion::AudioClipBase&> (*clips[i - 1]);
        const auto& after = dynamic_cast<tracktion::AudioClipBase&> (*clips[i]);
        const auto a = before.getPosition(), b = after.getPosition();
        // The offsets of looped clips are compared unwrapped: Tracktion counts the repeats from there (ADR T-120-2).
        if (!isSame (b.getStart() - a.getEnd()) || !isSame ((b.getStart() - a.getStart()) - (b.offset - a.offset)) ||
            before.getFadeOut() > tracktion::TimeDuration() || after.getFadeIn() > tracktion::TimeDuration() ||
            !haveSameSettings (before.state, after.state))
            return false;
    }
    return true;
}

tracktion::Clip::Ptr replaceWithLongerClip (const std::vector<tracktion::Clip::Ptr>& clips)
{
    const auto& first = dynamic_cast<tracktion::AudioClipBase&> (*clips.front());
    const auto& last = dynamic_cast<tracktion::AudioClipBase&> (*clips.back());
    auto state = first.state.createCopy();
    // As they play: Tracktion shortens stored fades that do not fit the clip.
    state.setProperty (IDs::fadeIn, first.getFadeIn().inSeconds(), nullptr);
    state.setProperty (IDs::fadeOut, last.getFadeOut().inSeconds(), nullptr);
    return replaceClips (clips, state, tracktion::TrackItem::Type::wave, first.getPosition().getOffset());
}

tracktion::Clip::Ptr replaceWithRenderedClip (const std::vector<tracktion::Clip::Ptr>& clips,
                                              const StoredAudioFile& stored, tracktion::TimeDuration offset)
{
    const bool warped =
        std::any_of (clips.begin(), clips.end(), [] (const auto& clip) { return warpSourceBpm (*clip).has_value(); });
    juce::ValueTree state (IDs::AUDIOCLIP);
    state.setProperty (IDs::source, juce::String (stored.relativePath), nullptr);
    const auto joined = replaceClips (clips, state, tracktion::TrackItem::Type::wave, offset);
    if (auto* audioClip = dynamic_cast<tracktion::WaveAudioClip*> (joined.get()); audioClip != nullptr && warped)
        setClipWarp (*audioClip, audioClip->edit.tempoSequence.getBpmAt (audioClip->getPosition().getStart()));
    return joined;
}
} // namespace vibe::model
