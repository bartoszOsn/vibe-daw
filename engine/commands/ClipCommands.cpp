#include "ClipCommands.h"

#include "ClipCommandSupport.h"
#include "GestureSupport.h"

#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/AudioClipEdits.h"
#include "vibe/model/AudioFiles.h"
#include "vibe/model/ClipLoops.h"
#include "vibe/model/Clips.h"
#include "vibe/model/Humanize.h"
#include "vibe/model/Tracks.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace vibe::commands
{
namespace
{
namespace sc = vibe::schema::commands;
using namespace clip_support;

CommandFailure noteNotFound (const std::string& clipId, const std::string& noteId)
{
    return CommandFailure (ErrorCode::noteNotFound, "Clip \"" + clipId + "\" has no note with id \"" + noteId + "\"",
                           nlohmann::json{{"clipId", clipId}, {"noteId", noteId}});
}

/** invalid_params for a note start at or after `notesEnd` (model::playedNotesEnd()). */
CommandFailure startBeyond (const std::string& path, tracktion::Clip& clip, double notesEnd)
{
    return invalidParam (path, std::string ("must be less than ") +
                                   (clip.isLooping() ? "the end of the clip's loop (beat " : "the clip length (") +
                                   std::to_string (notesEnd) + (clip.isLooping() ? ")" : " beats)"));
}

std::string noteIdOf (const tracktion::MidiNote& note)
{
    return note.state.getProperty (model::noteIdProperty()).toString().toStdString();
}

/** Notes chosen by an optional `noteIds` parameter (absent = all notes of the clip; repeated ids count once). */
struct NoteSelection
{
    std::vector<tracktion::MidiNote*> notes;
    std::set<std::string> ids;
};

NoteSelection selectNotes (tracktion::MidiClip& clip, const std::string& clipId,
                           const std::optional<std::vector<std::string>>& noteIds)
{
    NoteSelection selection;
    if (!noteIds)
    {
        for (auto* note : clip.getSequence().getNotes())
        {
            selection.notes.push_back (note);
            selection.ids.insert (noteIdOf (*note));
        }
        return selection;
    }

    for (const auto& noteId : *noteIds)
    {
        if (!selection.ids.insert (noteId).second)
            continue;
        auto* note = model::findNote (clip, noteId);
        if (note == nullptr)
            throw noteNotFound (clipId, noteId);
        selection.notes.push_back (note);
    }
    return selection;
}

/** The clip's notes (notes.list order) whose ids are in `ids`. */
std::vector<schema::Note> notesWithIds (tracktion::MidiClip& clip, const std::set<std::string>& ids)
{
    auto notes = model::noteList (clip);
    std::erase_if (notes, [&ids] (const schema::Note& note) { return !ids.contains (note.id); });
    return notes;
}

/** `value` moved by `strength` towards `target`, rounded with model::roundBeats(); unchanged if it does not move. */
double moveTowards (double value, double target, double strength)
{
    const auto delta = strength * (target - value);
    return delta == 0.0 ? value : model::roundBeats (value + delta);
}

std::map<std::string, tracktion::MidiNote*> notesById (tracktion::MidiClip& clip)
{
    std::map<std::string, tracktion::MidiNote*> result;
    for (auto* note : clip.getSequence().getNotes())
        result.emplace (noteIdOf (*note), note);
    return result;
}

/** Gives the clip's notes the start, length and velocity of those with their ids in `values`; ids of notes that are
   gone are skipped. Returns the notes as they were. */
std::vector<schema::Note> writeNotes (tracktion::MidiClip& clip, const std::vector<schema::Note>& values,
                                      model::ChangeMode mode)
{
    std::vector<schema::Note> before;
    const auto notes = notesById (clip);
    auto* undoManager = model::undoManagerFor (clip.edit, mode);
    for (const auto& value : values)
    {
        const auto found = notes.find (value.id);
        if (found == notes.end())
            continue;
        auto& note = *found->second;
        auto old = value;
        old.start = note.getStartBeat().inBeats();
        old.length = note.getLengthBeats().inBeats();
        old.velocity = note.getVelocity();
        before.push_back (std::move (old));
        note.setStartAndLength (tracktion::BeatPosition::fromBeats (value.start),
                                tracktion::BeatDuration::fromBeats (value.length), undoManager);
        note.setVelocity (static_cast<int> (value.velocity), undoManager);
    }
    return before;
}

/** The notes notes.humanize changes: `noteIds`, or all that are heard (not those outside a loop or behind the end). */
std::set<std::string> notesToHumanize (tracktion::MidiClip& clip, const schema::NotesHumanizeParams& params)
{
    if (params.noteIds)
        return {params.noteIds->begin(), params.noteIds->end()};
    std::set<std::string> ids;
    const auto place = model::humanizePlace (clip);
    for (const auto& note : model::noteList (clip))
        if (model::isHeard (note, place))
            ids.insert (note.id);
    return ids;
}

/** Humanizes the clip as it is now (nothing if it is gone) and returns what takes the change back. */
Preview::Restore humanize (CommandContext& context, const schema::NotesHumanizeParams& params, model::ChangeMode mode)
{
    auto* clip = model::findMidiClip (context.requireProject().edit(), params.clipId);
    if (clip == nullptr)
        return {};

    model::HumanizeSettings settings;
    settings.amount = params.amount.value_or (settings.amount);
    settings.timing = params.timing.value_or (settings.timing);
    settings.velocity = params.velocity.value_or (settings.velocity);
    settings.length = params.length.value_or (settings.length);
    settings.character = params.character.value_or (settings.character);
    settings.seed = params.seed.value_or (settings.seed);

    const auto changed = model::humanizedNotes (model::noteList (*clip), notesToHumanize (*clip, params), settings,
                                                model::humanizePlace (*clip));
    return [&context, clipId = params.clipId, before = writeNotes (*clip, changed, mode)]
    {
        if (auto* shown = model::findMidiClip (context.requireProject().edit(), clipId))
            writeNotes (*shown, before, model::ChangeMode::live);
    };
}
} // namespace

void registerClipCommands (CommandDispatcher& dispatcher)
{
    dispatcher.registerHandler<sc::ClipCreateMidi> (
        [] (CommandContext& context, const schema::ClipCreateMidiParams& params)
        {
            auto& edit = context.requireProject().edit();
            auto& track = requireMidiTrack (edit, params.trackId, "params.trackId");
            requirePositive (params.length, "params.length");

            juce::String name = track.getName();
            if (params.name)
            {
                name = toJuceString (*params.name);
                if (const auto problem = model::clipNameProblem (name))
                    throw invalidParam ("params.name", *problem);
            }

            const model::BeatSpan span{params.start, params.start + params.length};
            requireFreeSpan (track, span, nullptr, "params.length");
            requireRoomForClip (track);

            const auto clip = model::insertMidiClip (track, name, span);
            if (clip == nullptr)
                throw std::runtime_error ("Tracktion did not create the clip");

            return schema::ClipCreateMidiResult{model::toSchemaClip (*clip)};
        });

    dispatcher.registerHandler<sc::ClipDelete> (
        [] (CommandContext& context, const schema::ClipDeleteParams& params)
        {
            auto& edit = context.requireProject().edit();
            // Any clip kind: MIDI, or audio (T-021).
            const tracktion::Clip::Ptr clip = &requireAnyClip (edit, params.clipId); // alive until done
            clip->removeFromParent();
            return schema::ClipDeleteResult{params.clipId};
        });

    dispatcher.registerHandler<sc::ClipMove> (
        [] (CommandContext& context, const schema::ClipMoveParams& params)
        {
            auto& edit = context.requireProject().edit();
            auto& clip = requireAnyClip (edit, params.clipId); // MIDI or audio (T-022)
            auto* current = model::trackOf (clip);
            if (current == nullptr)
                throw std::runtime_error ("The clip is not on an arrangement track");

            auto& target = params.trackId ? requireTrackFor (clip, *params.trackId, "params.trackId") : *current;

            const auto reported = model::toSchemaClip (clip);
            const auto start = params.start.value_or (reported.start);
            if (&target == current && start == reported.start)
                return schema::ClipMoveResult{reported}; // already there: no change, no undo step

            const auto span = model::clipSpan (clip);
            requireFreeSpan (target, {start, start + (span.end - span.start)}, &clip, "params.start");
            if (&target != current)
                requireRoomForClip (target);

            model::moveClip (clip, target, start);
            return schema::ClipMoveResult{model::toSchemaClip (clip)};
        });

    dispatcher.registerHandler<sc::ClipResize> (
        [] (CommandContext& context, const schema::ClipResizeParams& params)
        {
            auto& edit = context.requireProject().edit();
            auto& clip = requireAnyClip (edit, params.clipId); // MIDI or audio (T-022)
            requirePositive (params.length, "params.length");

            const auto reported = model::toSchemaClip (clip);
            if (params.length == reported.length)
                return schema::ClipResizeResult{reported}; // no change, no undo step

            auto* track = model::trackOf (clip);
            if (track == nullptr)
                throw std::runtime_error ("The clip is not on an arrangement track");

            const auto span = model::clipSpan (clip);
            requireFreeSpan (*track, {span.start, span.start + params.length}, &clip, "params.length");
            if (auto* audioClip = dynamic_cast<tracktion::WaveAudioClip*> (&clip);
                audioClip != nullptr && !audioClip->isLooping() && params.length > reported.length)
                requireWithinSource (clip, model::offsetBeats (*audioClip), params.length, "params.length");

            model::resizeClip (clip, params.length);
            return schema::ClipResizeResult{model::toSchemaClip (clip)};
        });

    dispatcher.registerHandler<sc::NotesAdd> (
        [] (CommandContext& context, const schema::NotesAddParams& params)
        {
            auto& edit = context.requireProject().edit();
            auto& clip = requireClip (edit, params.clipId);

            const auto notesEnd = model::playedNotesEnd (clip);
            for (std::size_t i = 0; i < params.notes.size(); ++i)
            {
                const auto& note = params.notes[i];
                const auto path = "params.notes[" + std::to_string (i) + "]";
                requirePositive (note.length, path + ".length");
                if (!(note.start < notesEnd))
                    throw startBeyond (path + ".start", clip, notesEnd);
            }

            return schema::NotesAddResult{model::addNotes (clip, params.notes)};
        });

    dispatcher.registerHandler<sc::NotesRemove> (
        [] (CommandContext& context, const schema::NotesRemoveParams& params)
        {
            auto& edit = context.requireProject().edit();
            auto& clip = requireClip (edit, params.clipId);

            std::vector<std::string> removedIds;
            std::vector<juce::ValueTree> states;
            std::set<std::string> seen;
            for (const auto& noteId : params.noteIds)
            {
                if (!seen.insert (noteId).second)
                    continue;

                auto* note = model::findNote (clip, noteId);
                if (note == nullptr)
                    throw noteNotFound (params.clipId, noteId);
                removedIds.push_back (noteId);
                states.push_back (note->state);
            }

            auto& sequenceState = clip.getSequence().state;
            for (auto& state : states)
                sequenceState.removeChild (state, &edit.getUndoManager());

            return schema::NotesRemoveResult{removedIds};
        });

    dispatcher.registerHandler<sc::NotesUpdate> (
        [] (CommandContext& context, const schema::NotesUpdateParams& params)
        {
            auto& edit = context.requireProject().edit();
            auto& clip = requireClip (edit, params.clipId);

            // Validate everything first, so an invalid entry changes nothing.
            const auto notesEnd = model::playedNotesEnd (clip);
            std::vector<tracktion::MidiNote*> targets;
            std::set<std::string> seen;
            for (std::size_t i = 0; i < params.notes.size(); ++i)
            {
                const auto& update = params.notes[i];
                const auto path = "params.notes[" + std::to_string (i) + "]";
                if (!seen.insert (update.id).second)
                    throw invalidParam (path + ".id", "note \"" + update.id + "\" is listed more than once");

                auto* note = model::findNote (clip, update.id);
                if (note == nullptr)
                    throw noteNotFound (params.clipId, update.id);

                if (update.start && !(*update.start < notesEnd))
                    throw startBeyond (path + ".start", clip, notesEnd);
                if (update.length)
                    requirePositive (*update.length, path + ".length");
                targets.push_back (note);
            }

            auto* undoManager = &edit.getUndoManager();
            for (std::size_t i = 0; i < params.notes.size(); ++i)
            {
                const auto& update = params.notes[i];
                auto& note = *targets[i];
                if (update.pitch)
                    note.setNoteNumber (static_cast<int> (*update.pitch), undoManager);
                if (update.velocity)
                    note.setVelocity (static_cast<int> (*update.velocity), undoManager);
                if (update.muted)
                    note.setMute (*update.muted, undoManager);
                if (update.start || update.length)
                    note.setStartAndLength (
                        update.start ? tracktion::BeatPosition::fromBeats (*update.start) : note.getStartBeat(),
                        update.length ? tracktion::BeatDuration::fromBeats (*update.length) : note.getLengthBeats(),
                        undoManager);
            }

            std::map<std::string, schema::Note> byId;
            for (auto& note : notesWithIds (clip, seen))
                byId.emplace (note.id, std::move (note));

            schema::NotesUpdateResult result;
            for (const auto& update : params.notes)
                result.notes.push_back (byId.at (update.id));
            return result;
        });

    dispatcher.registerHandler<sc::NotesQuantize> (
        [] (CommandContext& context, const schema::NotesQuantizeParams& params)
        {
            auto& edit = context.requireProject().edit();
            auto& clip = requireClip (edit, params.clipId);
            auto selection = selectNotes (clip, params.clipId, params.noteIds);
            const auto loop = model::clipLoop (clip);
            const auto loopEnd = loop ? loop->start + loop->length : 0.0;
            const auto startsInLoop = [&] (double start)
            { return start >= loop->start - model::clipOverlapTolerance && start < loopEnd; };
            if (loop && !params.noteIds)
            {
                // T-120: only the notes that start in the loop, so quantizing never makes a hidden note audible.
                std::erase_if (selection.notes, [&] (tracktion::MidiNote* note)
                               { return !startsInLoop (note->getStartBeat().inBeats()); });
                selection.ids.clear();
                for (auto* note : selection.notes)
                    selection.ids.insert (noteIdOf (*note));
            }

            const auto grid = params.grid; // 1e-6..64 (schema)
            const auto strength = params.strength.value_or (1.0);
            const auto quantizeEnds = params.quantizeEnds.value_or (false);

            // The grid is on the song timeline; note positions are relative to the clip start.
            // The grid index is rounded to 1e-9 before std::round so that "halfway rounds to the later line"
            // also holds for grids that are not binary fractions (0.15 / 0.1 = 1.4999999999999998 -> 1.5 -> 2).
            // A looped clip is quantized on the grid its first repeat is heard on.
            const auto origin = model::noteGridOrigin (clip);
            const auto nearestLine = [grid, origin] (double relative)
            { return std::round (model::roundBeats ((origin + relative) / grid)) * grid - origin; };

            auto* undoManager = &edit.getUndoManager();
            for (auto* note : selection.notes)
            {
                const auto start = note->getStartBeat().inBeats();
                const auto length = note->getLengthBeats().inBeats();
                const bool inLoop = loop && startsInLoop (start);
                // Never before the clip start, or the loop start.
                const auto startTarget = std::max (inLoop ? loop->start : 0.0, nearestLine (start));
                auto newStart = moveTowards (start, startTarget, strength);

                auto newLength = length;
                if (quantizeEnds)
                {
                    const auto end = start + length;
                    auto endTarget = nearestLine (end);
                    if (!(endTarget > startTarget))
                        endTarget = startTarget + grid; // never collapse a note to zero length
                    const auto newEnd = moveTowards (end, endTarget, strength);
                    if (newEnd != end || newStart != start)
                    {
                        const auto rounded = model::roundBeats (newEnd - newStart);
                        newLength = rounded > 0.0 ? rounded : length;
                    }
                }

                // At the loop end it would not be heard. The next repeat starts there, so the loop start sounds the
                // same.
                if (inLoop && newStart >= loopEnd - model::clipOverlapTolerance)
                    newStart = model::roundBeats (std::max (loop->start, newStart - loop->length));

                if (newStart != start || newLength != length)
                    note->setStartAndLength (tracktion::BeatPosition::fromBeats (newStart),
                                             tracktion::BeatDuration::fromBeats (newLength), undoManager);
            }

            return schema::NotesQuantizeResult{notesWithIds (clip, selection.ids)};
        });

    // T-156
    dispatcher.registerHandler<sc::NotesSplit> (
        [] (CommandContext& context, const schema::NotesSplitParams& params)
        {
            auto& edit = context.requireProject().edit();
            auto& clip = requireClip (edit, params.clipId);
            auto selection = selectNotes (clip, params.clipId, params.noteIds);
            if (!(params.at < model::playedNotesEnd (clip)))
                throw startBeyond ("params.at", clip, model::playedNotesEnd (clip));
            for (const auto* note : selection.notes)
            {
                const auto start = note->getStartBeat().inBeats();
                const auto end = start + note->getLengthBeats().inBeats();
                if (!(params.at - start > model::minClipLengthBeats && end - params.at > model::minClipLengthBeats))
                    throw CommandFailure (ErrorCode::invalidParams,
                                          "params.at: must be inside every note, but note \"" + noteIdOf (*note) +
                                              "\" lasts from beat " + std::to_string (start) + " to " +
                                              std::to_string (end),
                                          nlohmann::json{{"path", "params.at"}, {"noteId", noteIdOf (*note)}});
            }

            schema::NotesSplitResult result;
            result.newNoteIds = model::splitNotes (clip, selection.notes, params.at);
            selection.ids.insert (result.newNoteIds.begin(), result.newNoteIds.end());
            result.notes = notesWithIds (clip, selection.ids);
            return result;
        });

    // T-156: with `gesture` a preview (Previews.h).
    dispatcher.registerHandler<sc::NotesHumanize> (
        [] (CommandContext& context, const schema::NotesHumanizeParams& params)
        {
            auto& edit = context.requireProject().edit();
            auto variant = nlohmann::json (params);
            variant.erase ("gesture");

            gesture_support::PreviewedChange change;
            change.method = sc::NotesHumanize::name;
            change.target = "clip:" + params.clipId + ":notes";
            change.variant = variant.dump();
            change.cancels = params.amount && juce::exactlyEqual (*params.amount, 0.0);
            change.check = [&]
            {
                const auto notes = notesById (requireClip (edit, params.clipId));
                if (params.noteIds)
                    for (const auto& noteId : *params.noteIds)
                        if (!notes.contains (noteId))
                            throw noteNotFound (params.clipId, noteId);
            };
            change.apply = [&context, params] (model::ChangeMode mode) { return humanize (context, params, mode); };
            gesture_support::applyPreviewed (context, params.gesture, std::move (change));

            auto* clip = model::findMidiClip (edit, params.clipId);
            if (clip == nullptr)
                return schema::NotesHumanizeResult{}; // the call changed nothing (see applyPreviewed)
            return schema::NotesHumanizeResult{notesWithIds (*clip, notesToHumanize (*clip, params))};
        });

    dispatcher.registerHandler<sc::NotesTranspose> (
        [] (CommandContext& context, const schema::NotesTransposeParams& params)
        {
            auto& edit = context.requireProject().edit();
            auto& clip = requireClip (edit, params.clipId);
            const auto selection = selectNotes (clip, params.clipId, params.noteIds);
            const auto semitones = params.semitones; // -127..127 (schema)

            if (semitones != 0)
            {
                for (const auto& note : notesWithIds (clip, selection.ids))
                {
                    const auto pitch = note.pitch + semitones;
                    if (pitch < 0 || pitch > 127)
                        throw CommandFailure (ErrorCode::invalidParams,
                                              "params.semitones: note \"" + note.id + "\" (pitch " +
                                                  std::to_string (note.pitch) + ") would get pitch " +
                                                  std::to_string (pitch) + ", outside the MIDI range 0..127",
                                              nlohmann::json{{"path", "params.semitones"}, {"noteId", note.id}});
                }

                auto* undoManager = &edit.getUndoManager();
                for (auto* note : selection.notes)
                    note->setNoteNumber (note->getNoteNumber() + static_cast<int> (semitones), undoManager);
            }

            return schema::NotesTransposeResult{notesWithIds (clip, selection.ids)};
        });

    dispatcher.registerHandler<sc::NotesList> (
        [] (CommandContext& context, const schema::NotesListParams& params)
        {
            auto& edit = context.requireProject().edit();
            return schema::NotesListResult{params.clipId, model::noteList (requireClip (edit, params.clipId))};
        });
}
} // namespace vibe::commands
