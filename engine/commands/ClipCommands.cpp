#include "ClipCommands.h"

#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/Clips.h"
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

juce::String toJuceString (const std::string& text)
{
    return juce::String::fromUTF8 (text.data(), static_cast<int> (text.size()));
}

CommandFailure invalidParam (const std::string& path, const std::string& reason)
{
    return CommandFailure (ErrorCode::invalidParams, path + ": " + reason, nlohmann::json{{"path", path}});
}

/** The track with this id; it must be a MIDI track (`path` names the parameter for the error). */
tracktion::AudioTrack& requireMidiTrack (tracktion::Edit& edit, const std::string& trackId, const std::string& path)
{
    auto* track = model::findTrack (edit, trackId);
    if (track == nullptr)
        throw CommandFailure (ErrorCode::trackNotFound, "No track with id \"" + trackId + "\"",
                              nlohmann::json{{"trackId", trackId}});

    if (model::trackKind (*track) != schema::TrackKind::midi)
        throw invalidParam (path, "track \"" + trackId + "\" is an audio track; MIDI clips can only be on MIDI tracks");

    return *track;
}

tracktion::MidiClip& requireClip (tracktion::Edit& edit, const std::string& clipId)
{
    if (auto* clip = model::findMidiClip (edit, clipId))
        return *clip;

    throw CommandFailure (ErrorCode::clipNotFound, "No clip with id \"" + clipId + "\"",
                          nlohmann::json{{"clipId", clipId}});
}

void requirePositive (double value, const std::string& path)
{
    if (!(value > 0.0))
        throw invalidParam (path, "must be greater than 0");
}

/** Checks that `span` fits the Edit and does not overlap another clip on `track`. */
void requireFreeSpan (tracktion::AudioTrack& track, const model::BeatSpan& span, const tracktion::Clip* ignore,
                      const std::string& lengthPath)
{
    if (!model::fitsInEdit (track.edit, span))
        throw invalidParam (lengthPath, "the clip would end after the maximum project length (48 hours)");

    if (auto* other = model::findOverlappingClip (track, span, ignore))
    {
        const auto otherSpan = model::clipSpan (*other);
        const auto trackId = track.itemID.toString().toStdString();
        const auto otherId = other->itemID.toString().toStdString();
        throw CommandFailure (ErrorCode::clipOverlap,
                              "The clip would overlap clip \"" + otherId + "\" (beats " +
                                  std::to_string (otherSpan.start) + " to " + std::to_string (otherSpan.end) +
                                  ") on track \"" + trackId + "\"",
                              nlohmann::json{{"trackId", trackId}, {"clipId", otherId}});
    }
}

CommandFailure noteNotFound (const std::string& clipId, const std::string& noteId)
{
    return CommandFailure (ErrorCode::noteNotFound, "Clip \"" + clipId + "\" has no note with id \"" + noteId + "\"",
                           nlohmann::json{{"clipId", clipId}, {"noteId", noteId}});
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

/** Rounds a beat value to model::beatReportResolution (1e-9). Dividing by the exact integer 1e9 (instead of
    multiplying by 1e-9) yields the double closest to the decimal value, e.g. exactly 1.035. */
double roundBeats (double beats)
{
    constexpr double stepsPerBeat = 1.0e9; // 1 / model::beatReportResolution
    return std::round (beats * stepsPerBeat) / stepsPerBeat;
}

/** `value` moved by `strength` towards `target`, rounded with roundBeats(); unchanged if it does not move. */
double moveTowards (double value, double target, double strength)
{
    const auto delta = strength * (target - value);
    return delta == 0.0 ? value : roundBeats (value + delta);
}

void requireRoomForClip (tracktion::AudioTrack& track)
{
    const auto limit = model::maxClipsPerTrack (track.edit);
    if (track.getClips().size() >= limit)
        throw CommandFailure (ErrorCode::limitExceeded,
                              "The track already has the maximum number of clips (" + std::to_string (limit) + ")",
                              nlohmann::json{{"what", "clips"}, {"limit", limit}});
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
            const tracktion::Clip::Ptr clip = &requireClip (edit, params.clipId); // alive until done
            clip->removeFromParent();
            return schema::ClipDeleteResult{params.clipId};
        });

    dispatcher.registerHandler<sc::ClipMove> (
        [] (CommandContext& context, const schema::ClipMoveParams& params)
        {
            auto& edit = context.requireProject().edit();
            auto& clip = requireClip (edit, params.clipId);
            auto* current = model::trackOf (clip);
            if (current == nullptr)
                throw std::runtime_error ("The clip is not on an arrangement track");

            auto& target = params.trackId ? requireMidiTrack (edit, *params.trackId, "params.trackId") : *current;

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
            auto& clip = requireClip (edit, params.clipId);
            requirePositive (params.length, "params.length");

            const auto reported = model::toSchemaClip (clip);
            if (params.length == reported.length)
                return schema::ClipResizeResult{reported}; // no change, no undo step

            auto* track = model::trackOf (clip);
            if (track == nullptr)
                throw std::runtime_error ("The clip is not on an arrangement track");

            const auto span = model::clipSpan (clip);
            requireFreeSpan (*track, {span.start, span.start + params.length}, &clip, "params.length");

            model::resizeClip (clip, params.length);
            return schema::ClipResizeResult{model::toSchemaClip (clip)};
        });

    dispatcher.registerHandler<sc::NotesAdd> (
        [] (CommandContext& context, const schema::NotesAddParams& params)
        {
            auto& edit = context.requireProject().edit();
            auto& clip = requireClip (edit, params.clipId);

            const auto clipLength = model::toSchemaClip (clip).length;
            for (std::size_t i = 0; i < params.notes.size(); ++i)
            {
                const auto& note = params.notes[i];
                const auto path = "params.notes[" + std::to_string (i) + "]";
                requirePositive (note.length, path + ".length");
                if (!(note.start < clipLength))
                    throw invalidParam (path + ".start", "must be less than the clip length (" +
                                                             std::to_string (clipLength) + " beats)");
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
            const auto clipLength = model::toSchemaClip (clip).length;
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

                if (update.start && !(*update.start < clipLength))
                    throw invalidParam (path + ".start", "must be less than the clip length (" +
                                                             std::to_string (clipLength) + " beats)");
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
            const auto selection = selectNotes (clip, params.clipId, params.noteIds);

            const auto grid = params.grid; // 1e-6..64 (schema)
            const auto strength = params.strength.value_or (1.0);
            const auto quantizeEnds = params.quantizeEnds.value_or (false);

            // The grid is on the song timeline; note positions are relative to the clip start.
            // The grid index is rounded to 1e-9 before std::round so that "halfway rounds to the later line"
            // also holds for grids that are not binary fractions (0.15 / 0.1 = 1.4999999999999998 -> 1.5 -> 2).
            const auto clipStart = model::toSchemaClip (clip).start;
            const auto nearestLine = [grid, clipStart] (double relative)
            { return std::round (roundBeats ((clipStart + relative) / grid)) * grid - clipStart; };

            auto* undoManager = &edit.getUndoManager();
            for (auto* note : selection.notes)
            {
                const auto start = note->getStartBeat().inBeats();
                const auto length = note->getLengthBeats().inBeats();
                const auto startTarget = std::max (0.0, nearestLine (start)); // never before the clip start
                const auto newStart = moveTowards (start, startTarget, strength);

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
                        const auto rounded = roundBeats (newEnd - newStart);
                        newLength = rounded > 0.0 ? rounded : length;
                    }
                }

                if (newStart != start || newLength != length)
                    note->setStartAndLength (tracktion::BeatPosition::fromBeats (newStart),
                                             tracktion::BeatDuration::fromBeats (newLength), undoManager);
            }

            return schema::NotesQuantizeResult{notesWithIds (clip, selection.ids)};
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
