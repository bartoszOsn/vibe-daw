#include "ClipCommands.h"

#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/Clips.h"
#include "vibe/model/Tracks.h"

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
                    throw CommandFailure (ErrorCode::noteNotFound,
                                          "Clip \"" + params.clipId + "\" has no note with id \"" + noteId + "\"",
                                          nlohmann::json{{"clipId", params.clipId}, {"noteId", noteId}});
                removedIds.push_back (noteId);
                states.push_back (note->state);
            }

            auto& sequenceState = clip.getSequence().state;
            for (auto& state : states)
                sequenceState.removeChild (state, &edit.getUndoManager());

            return schema::NotesRemoveResult{removedIds};
        });

    dispatcher.registerHandler<sc::NotesList> (
        [] (CommandContext& context, const schema::NotesListParams& params)
        {
            auto& edit = context.requireProject().edit();
            return schema::NotesListResult{params.clipId, model::noteList (requireClip (edit, params.clipId))};
        });
}
} // namespace vibe::commands
