#include "ClipEditCommands.h"

#include "ClipCommandSupport.h"

#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/AudioClipEdits.h"
#include "vibe/model/ClipEdits.h"
#include "vibe/model/ClipLoops.h"
#include "vibe/model/Clips.h"

#include <stdexcept>
#include <string>

namespace vibe::commands
{
namespace
{
namespace sc = vibe::schema::commands;
using namespace clip_support;

std::string beatText (double beats)
{
    return juce::String (beats, 6).trimCharactersAtEnd ("0").trimCharactersAtEnd (".").toStdString();
}
} // namespace

void registerClipEditCommands (CommandDispatcher& dispatcher)
{
    dispatcher.registerHandler<sc::ClipDuplicate> (
        [] (CommandContext& context, const schema::ClipDuplicateParams& params)
        {
            auto& edit = context.requireProject().edit();
            auto& source = requireAnyClip (edit, params.clipId); // MIDI or audio (T-022)
            auto& current = requireTrackOf (source);
            auto& target = params.trackId ? requireTrackFor (source, *params.trackId, "params.trackId") : current;

            const auto reported = model::toSchemaClip (source);
            const auto span = model::clipSpan (source);
            const auto start = params.start.value_or (reported.start + reported.length);
            requireFreeSpan (target, {start, start + (span.end - span.start)}, nullptr, "params.start");
            requireRoomForClip (target);

            tracktion::Clip::Ptr copy;
            if (auto* audioClip = dynamic_cast<tracktion::WaveAudioClip*> (&source))
                copy = model::duplicateAudioClip (*audioClip, target, start);
            else
                copy = model::duplicateMidiClip (dynamic_cast<tracktion::MidiClip&> (source), target, start);
            if (copy == nullptr)
                throw std::runtime_error ("Tracktion did not create the copy");

            return schema::ClipDuplicateResult{model::toSchemaClip (*copy)};
        });

    dispatcher.registerHandler<sc::ClipSplit> (
        [] (CommandContext& context, const schema::ClipSplitParams& params)
        {
            auto& edit = context.requireProject().edit();
            auto& clip = requireAnyClip (edit, params.clipId); // MIDI or audio (T-022)
            auto& track = requireTrackOf (clip);
            requireNotLooped (clip, "clip.split"); // T-120

            // Both parts must be longer than the minimum clip length, so they are real clips.
            const auto reported = model::toSchemaClip (clip);
            const auto end = reported.start + reported.length;
            if (!(params.beat > reported.start + model::minClipLengthBeats &&
                  params.beat < end - model::minClipLengthBeats))
                throw invalidParam ("params.beat", "must lie strictly inside the clip (between beat " +
                                                       beatText (reported.start) + " and beat " + beatText (end) + ")");
            requireRoomForClip (track);

            tracktion::Clip::Ptr second;
            if (auto* audioClip = dynamic_cast<tracktion::WaveAudioClip*> (&clip))
                second = model::splitAudioClip (*audioClip, params.beat);
            else
                second = model::splitMidiClip (dynamic_cast<tracktion::MidiClip&> (clip), params.beat);
            if (second == nullptr)
                throw std::runtime_error ("Tracktion did not create the second part");

            return schema::ClipSplitResult{model::toSchemaClip (clip), model::toSchemaClip (*second)};
        });

    dispatcher.registerHandler<sc::ClipSetStart> (
        [] (CommandContext& context, const schema::ClipSetStartParams& params)
        {
            auto& edit = context.requireProject().edit();
            auto& clip = requireAnyClip (edit, params.clipId); // MIDI or audio
            auto& track = requireTrackOf (clip);

            const auto reported = model::toSchemaClip (clip);
            const auto end = reported.start + reported.length;
            // The schema minimum (0) is checked again so the model never sees another value (also rejects NaN).
            if (!(params.start >= 0.0))
                throw invalidParam ("params.start", "must be >= 0");
            if (!(params.start < end - model::clipOverlapTolerance))
                throw invalidParam ("params.start", "must be less than the clip end (beat " + beatText (end) + ")");
            if (params.start == reported.start)
                return schema::ClipSetStartResult{reported, {}}; // no change, no undo step

            const auto span = model::clipSpan (clip);
            requireFreeSpan (track, {params.start, span.end}, &clip, "params.start");

            if (clip.isLooping()) // T-119: only the place inside the loop changes; there is always content before it
            {
                model::setLoopedClipStart (clip, params.start);
                return schema::ClipSetStartResult{model::toSchemaClip (clip), {}};
            }

            if (auto* audioClip = dynamic_cast<tracktion::WaveAudioClip*> (&clip))
            {
                const auto offset = model::offsetBeats (*audioClip) + (params.start - span.start);
                if (offset < -model::clipOverlapTolerance)
                    throw invalidParam ("params.start", "an audio clip cannot start before the beginning of its file "
                                                        "(earliest start: beat " +
                                                            beatText (reported.start - *reported.offset) + ")");
                model::setAudioClipStart (*audioClip, params.start);
                return schema::ClipSetStartResult{model::toSchemaClip (clip), {}};
            }

            auto removed = model::setMidiClipStart (dynamic_cast<tracktion::MidiClip&> (clip), params.start);
            return schema::ClipSetStartResult{model::toSchemaClip (clip), std::move (removed)};
        });

    // T-119: loop rules in docs/decisions/T-119.md.
    dispatcher.registerHandler<sc::ClipSetLoop> (
        [] (CommandContext& context, const schema::ClipSetLoopParams& params)
        {
            auto& edit = context.requireProject().edit();
            auto& clip = requireAnyClip (edit, params.clipId); // MIDI or audio
            const auto reported = model::toSchemaClip (clip);

            if (!params.enabled)
            {
                if (params.loopStart || params.loopLength)
                    throw invalidParam (params.loopStart ? "params.loopStart" : "params.loopLength",
                                        "cannot be set while switching the loop off");
                auto removed = model::removeClipLoop (clip); // nothing to do (no undo step) if it is not looped
                return schema::ClipSetLoopResult{model::toSchemaClip (clip), std::move (removed)};
            }

            // Omitted values, and values equal to the reported ones, keep the exact current value.
            const auto current = model::clipLoop (clip);
            const auto content = model::contentAtClipStart (clip);
            auto start = current ? current->start : content;
            if (params.loopStart && *params.loopStart != model::roundBeats (start))
                start = *params.loopStart;
            // Without a loop so far: up to the end of what the clip plays.
            const auto span = model::clipSpan (clip);
            auto length = current ? current->length : model::roundBeats (content + (span.end - span.start) - start);
            if (params.loopLength && *params.loopLength != model::roundBeats (length))
                length = *params.loopLength;

            if (!(start >= 0.0)) // schema minimum; also rejects NaN
                throw invalidParam ("params.loopStart", "must be >= 0");
            if (!(length >= model::minClipLoopLengthBeats))
                throw invalidParam (params.loopStart && !params.loopLength ? "params.loopStart" : "params.loopLength",
                                    "the loop would be " + beatText (length) + " beats long; it must be at least " +
                                        beatText (model::minClipLoopLengthBeats) + " beats (pass loopLength)");
            if (!model::fitsInEdit (edit, {0.0, start + length}))
                throw invalidParam (params.loopLength ? "params.loopLength" : "params.loopStart",
                                    "the loop would end after the maximum project length (48 hours)");
            if (auto* audioClip = dynamic_cast<tracktion::WaveAudioClip*> (&clip))
                if (const auto seconds = model::sourceLengthSeconds (*audioClip))
                    if (const auto beats = *seconds * model::beatsPerSecondAt (clip);
                        !(start < beats - model::clipOverlapTolerance))
                        throw invalidParam ("params.loopStart", "must be less than the length of the audio file (" +
                                                                    beatText (beats) + " beats)");

            if (!current || start != current->start || length != current->length)
                model::setClipLoop (clip, start, length);
            return schema::ClipSetLoopResult{model::toSchemaClip (clip), {}};
        });

    dispatcher.registerHandler<sc::ClipUpdate> (
        [] (CommandContext& context, const schema::ClipUpdateParams& params)
        {
            auto& edit = context.requireProject().edit();
            auto& clip = requireAnyClip (edit, params.clipId); // MIDI or audio (T-022)

            // Validate everything first, so an invalid property changes nothing.
            std::optional<juce::String> name;
            if (params.name)
            {
                name = toJuceString (*params.name);
                if (const auto problem = model::clipNameProblem (*name))
                    throw invalidParam ("params.name", *problem);
            }

            std::optional<juce::Colour> colour;
            if (params.color)
            {
                colour = model::parseClipColour (*params.color);
                if (!colour)
                    throw invalidParam ("params.color", "must be a color of the form \"#RRGGBB\" (hex digits)");
            }

            // Only real changes are applied, so an update to the current values adds no undo step.
            if (name && *name != clip.getName())
                clip.setName (*name);
            // RGB only: project.get reports no alpha, so an alpha-only difference is no visible change.
            if (colour && (colour->getARGB() & 0xFFFFFFu) != (clip.getColour().getARGB() & 0xFFFFFFu))
                clip.setColour (*colour);
            if (params.muted && *params.muted != clip.isMuted())
                clip.setMuted (*params.muted);

            return schema::ClipUpdateResult{model::toSchemaClip (clip)};
        });
}
} // namespace vibe::commands
