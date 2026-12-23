#include "ClipCommandSupport.h"

#include "vibe/model/AudioClipEdits.h"
#include "vibe/model/AudioFiles.h"
#include "vibe/model/Tracks.h"

#include <stdexcept>
#include <string>

namespace vibe::commands::clip_support
{
juce::String toJuceString (const std::string& text)
{
    return juce::String::fromUTF8 (text.data(), static_cast<int> (text.size()));
}

CommandFailure invalidParam (const std::string& path, const std::string& reason)
{
    return CommandFailure (ErrorCode::invalidParams, path + ": " + reason, nlohmann::json{{"path", path}});
}

namespace
{
/** "a MIDI track" / "an audio track" / "a return track" / "a group", for error messages. */
std::string kindPhrase (const tracktion::Track& track)
{
    switch (model::trackKind (track))
    {
    case schema::TrackKind::midi:
        return "a MIDI track";
    case schema::TrackKind::return_:
        return "a return track (return tracks hold no clips)";
    case schema::TrackKind::group:
        return "a group (groups hold no clips of their own; use one of its tracks)";
    case schema::TrackKind::audio:
        break;
    }
    return "an audio track";
}
} // namespace

tracktion::AudioTrack& requireMidiTrack (tracktion::Edit& edit, const std::string& trackId, const std::string& path)
{
    const auto* found = model::findTrack (edit, trackId);
    if (found == nullptr)
        throw CommandFailure (ErrorCode::trackNotFound, "No track with id \"" + trackId + "\"",
                              nlohmann::json{{"trackId", trackId}});

    if (model::trackKind (*found) != schema::TrackKind::midi)
        throw invalidParam (path, "track \"" + trackId + "\" is " + kindPhrase (*found) +
                                      "; MIDI clips can only be on MIDI tracks");

    return *model::findAudioTrack (edit, trackId);
}

tracktion::Clip& requireAnyClip (tracktion::Edit& edit, const std::string& clipId)
{
    if (auto* clip = model::findClip (edit, clipId))
        return *clip;

    throw CommandFailure (ErrorCode::clipNotFound, "No clip with id \"" + clipId + "\"",
                          nlohmann::json{{"clipId", clipId}});
}

tracktion::MidiClip& requireClip (tracktion::Edit& edit, const std::string& clipId)
{
    if (auto* clip = dynamic_cast<tracktion::MidiClip*> (&requireAnyClip (edit, clipId)))
        return *clip;

    throw invalidParam ("params.clipId",
                        "clip \"" + clipId + "\" is an audio clip; this command works on MIDI clips only");
}

tracktion::WaveAudioClip& requireAudioClip (tracktion::Edit& edit, const std::string& clipId)
{
    if (auto* clip = dynamic_cast<tracktion::WaveAudioClip*> (&requireAnyClip (edit, clipId)))
        return *clip;

    throw invalidParam ("params.clipId",
                        "clip \"" + clipId + "\" is a MIDI clip; this command works on audio clips only");
}

tracktion::AudioTrack& requireAudioTrack (tracktion::Edit& edit, const std::string& trackId, const std::string& path)
{
    const auto* found = model::findTrack (edit, trackId);
    if (found == nullptr)
        throw CommandFailure (ErrorCode::trackNotFound, "No track with id \"" + trackId + "\"",
                              nlohmann::json{{"trackId", trackId}});

    if (model::trackKind (*found) != schema::TrackKind::audio)
        throw invalidParam (path, "track \"" + trackId + "\" is " + kindPhrase (*found) +
                                      "; audio clips can only be on audio tracks");

    return *model::findAudioTrack (edit, trackId);
}

tracktion::AudioTrack& requireTrackFor (tracktion::Clip& clip, const std::string& trackId, const std::string& path)
{
    if (dynamic_cast<tracktion::WaveAudioClip*> (&clip) != nullptr)
        return requireAudioTrack (clip.edit, trackId, path);
    return requireMidiTrack (clip.edit, trackId, path);
}

void requireWithinSource (tracktion::Clip& clip, double offsetBeats, double lengthBeats, const std::string& path)
{
    auto* audioClip = dynamic_cast<tracktion::WaveAudioClip*> (&clip);
    if (audioClip == nullptr)
        return;
    const auto sourceSeconds = model::sourceLengthSeconds (*audioClip);
    if (!sourceSeconds)
        return; // missing file: nothing to check against (it plays silence anyway)

    const auto sourceBeats = *sourceSeconds * model::beatsPerSecondAt (*audioClip);
    if (offsetBeats + lengthBeats > sourceBeats + model::clipOverlapTolerance)
        throw invalidParam (path, "the clip would play past the end of its audio file (offset " +
                                      std::to_string (offsetBeats) + " + length " + std::to_string (lengthBeats) +
                                      " beats > file length " + std::to_string (sourceBeats) + " beats)");
}

void requireNotLooped (tracktion::Clip& clip, const std::string& command)
{
    if (clip.isLooping())
        throw invalidParam ("params.clipId", "clip \"" + clip.itemID.toString().toStdString() + "\" is looped; " +
                                                 command +
                                                 " does not support looped clips yet (switch the loop off "
                                                 "first: clip.setLoop with enabled = false)");
}

void requirePositive (double value, const std::string& path)
{
    if (!(value > 0.0))
        throw invalidParam (path, "must be greater than 0");
}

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

tracktion::AudioTrack& requireTrackOf (tracktion::Clip& clip)
{
    if (auto* track = model::trackOf (clip))
        return *track;
    throw std::runtime_error ("The clip is not on an arrangement track");
}
} // namespace vibe::commands::clip_support
