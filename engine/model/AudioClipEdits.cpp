#include "vibe/model/AudioClipEdits.h"

#include "vibe/model/Tracks.h"
#include "vibe/model/WarpMarkers.h"

#include <algorithm>

namespace vibe::model
{
namespace
{
/** Inserts `state` (a detached copy of an audio clip state) on `track` with `position`, and gives it the colour
    of `colourSource` (Tracktion recolours a clip whose colour equals the default on insertion). */
tracktion::WaveAudioClip::Ptr insertAudioCopy (juce::ValueTree state, tracktion::AudioTrack& track,
                                               const tracktion::Clip& colourSource,
                                               const tracktion::ClipPosition& position)
{
    // New ids for everything inside the copy (e.g. clip plugins); insertClipWithState then gives the clip its id.
    tracktion::EditItemID::remapIDs (state, nullptr, track.edit);

    auto* inserted =
        tracktion::insertClipWithState (track, state, colourSource.getName(), tracktion::TrackItem::Type::wave,
                                        position, tracktion::DeleteExistingClips::no, false);
    tracktion::WaveAudioClip::Ptr clip (dynamic_cast<tracktion::WaveAudioClip*> (inserted));
    if (clip != nullptr)
        clip->setColour (colourSource.getColour());
    return clip;
}

void setFadeSeconds (juce::ValueTree& state, double inSeconds, double outSeconds, juce::UndoManager* undoManager)
{
    state.setProperty (tracktion::IDs::fadeIn, inSeconds, undoManager);
    state.setProperty (tracktion::IDs::fadeOut, outSeconds, undoManager);
}
} // namespace

void useDirectAudioPlayback (tracktion::Edit& edit)
{
    for (auto* track : arrangementTracks (edit))
        for (auto* clip : track->getClips())
            if (auto* audioClip = dynamic_cast<tracktion::WaveAudioClip*> (clip))
                if (audioClip->state.getProperty (tracktion::IDs::proxyAllowed, true))
                    audioClip->state.setProperty (tracktion::IDs::proxyAllowed, false, nullptr);
}

double clipGainDb (const tracktion::WaveAudioClip& clip)
{
    // Read from the state (a double) rather than Tracktion's float accessor, so 0.1 reads back as 0.1.
    return static_cast<double> (clip.state.getProperty (tracktion::IDs::gain, 0.0));
}

void setClipGainDb (tracktion::WaveAudioClip& clip, double gainDb, ChangeMode mode)
{
    clip.state.setProperty (tracktion::IDs::gain, gainDb, undoManagerFor (clip.edit, mode));
}

StoredValue clipGainValue (tracktion::WaveAudioClip& clip)
{
    return StoredValue{clip.state, tracktion::IDs::gain};
}

std::vector<StoredValue> fadeValues (tracktion::WaveAudioClip& clip)
{
    return {StoredValue{clip.state, tracktion::IDs::fadeIn}, StoredValue{clip.state, tracktion::IDs::fadeOut}};
}

double beatsPerSecondAt (tracktion::Clip& clip)
{
    return clip.edit.tempoSequence.getBeatsPerSecondAt (clip.getPosition().getStart());
}

std::optional<double> sourceLengthSeconds (tracktion::WaveAudioClip& clip)
{
    const auto length = clip.getAudioFile().getLength();
    if (!(length > 0.0))
        return std::nullopt;
    return contentMap (clip).targetAt (length);
}

double offsetBeats (tracktion::WaveAudioClip& clip)
{
    return clip.getPosition().getOffset().inSeconds() * beatsPerSecondAt (clip);
}

void setOffset (tracktion::WaveAudioClip& clip, double beats, std::optional<double> newLengthBeats)
{
    auto position = clip.getPosition();
    position.offset = tracktion::TimeDuration::fromSeconds (beats / beatsPerSecondAt (clip));
    if (newLengthBeats)
        position.time = position.time.withEnd (beatsToTime (clip.edit, clipSpan (clip).start + *newLengthBeats));
    clip.setPosition (position);
}

FadeBeats fadeBeats (tracktion::WaveAudioClip& clip)
{
    const auto beatsPerSecond = beatsPerSecondAt (clip);
    return {clip.getFadeIn().inSeconds() * beatsPerSecond, clip.getFadeOut().inSeconds() * beatsPerSecond};
}

void setFades (tracktion::WaveAudioClip& clip, const FadeBeats& fades, ChangeMode mode)
{
    const auto beatsPerSecond = beatsPerSecondAt (clip);
    auto* undoManager = undoManagerFor (clip.edit, mode);
    // Written to the state directly: AudioClipBase::setFadeIn/setFadeOut rescale the other fade when the new
    // value and the old other fade together exceed the clip, so the result would depend on the call order.
    setFadeSeconds (clip.state, fades.in / beatsPerSecond, fades.out / beatsPerSecond, undoManager);
}

std::vector<StoredFadeBeats> storedFadeBeats (tracktion::Edit& edit)
{
    std::vector<StoredFadeBeats> result;
    for (auto* track : arrangementTracks (edit))
        for (auto* clip : track->getClips())
            if (auto* audioClip = dynamic_cast<tracktion::WaveAudioClip*> (clip))
            {
                // The stored values, not getFadeIn()/getFadeOut(), which are scaled down to fit the clip.
                const auto inSeconds = static_cast<double> (audioClip->state.getProperty (tracktion::IDs::fadeIn, 0.0));
                const auto outSeconds =
                    static_cast<double> (audioClip->state.getProperty (tracktion::IDs::fadeOut, 0.0));
                if (inSeconds == 0.0 && outSeconds == 0.0)
                    continue;
                const auto beatsPerSecond = beatsPerSecondAt (*audioClip);
                result.push_back (
                    {audioClip, {inSeconds * beatsPerSecond, outSeconds * beatsPerSecond}, beatsPerSecond});
            }
    return result;
}

void restoreFadeBeats (const std::vector<StoredFadeBeats>& fades)
{
    for (const auto& stored : fades)
    {
        auto* clip = stored.clip.get();
        // Skipped if the tempo at the clip did not change (e.g. a time signature change), so nothing is recorded.
        if (clip == nullptr || beatsPerSecondAt (*clip) == stored.beatsPerSecond)
            continue;
        setFades (*clip, stored.beats);
    }
}

tracktion::WaveAudioClip::Ptr duplicateAudioClip (tracktion::WaveAudioClip& source, tracktion::AudioTrack& target,
                                                  double startBeats)
{
    auto& edit = source.edit;
    const auto span = clipSpan (source);
    const tracktion::ClipPosition position{
        {beatsToTime (edit, startBeats), beatsToTime (edit, startBeats + (span.end - span.start))},
        source.getPosition().getOffset()};
    return insertAudioCopy (source.state.createCopy(), target, source, position);
}

tracktion::WaveAudioClip::Ptr splitAudioClip (tracktion::WaveAudioClip& clip, double beat)
{
    auto& edit = clip.edit;
    auto* track = trackOf (clip);
    if (track == nullptr)
        return {};

    const auto original = clip.getPosition();
    const auto splitTime = beatsToTime (edit, beat);
    const auto firstLength = (splitTime - original.getStart()).inSeconds();
    const auto secondLength = (original.getEnd() - splitTime).inSeconds();
    const auto fadeIn = clip.getFadeIn().inSeconds();
    const auto fadeOut = clip.getFadeOut().inSeconds();

    // The second part: same state, starts at the split and plays on from where the first part stops. In a looped clip
    // the offset is not wrapped into the loop (clipLoop() does that): Tracktion rounds the start of repeat n to a
    // sample, so both parts must count the repeats from the same place to sound like the whole clip.
    auto state = clip.state.createCopy();
    setFadeSeconds (state, 0.0, std::min (fadeOut, secondLength), nullptr);
    const tracktion::ClipPosition secondPosition{
        {splitTime, original.getEnd()}, original.getOffset() + tracktion::TimeDuration::fromSeconds (firstLength)};

    // The first part (the original clip) ends at the split.
    auto position = original;
    position.time = position.time.withEnd (splitTime);
    clip.setPosition (position);
    setFadeSeconds (clip.state, std::min (fadeIn, firstLength), 0.0, &edit.getUndoManager());

    return insertAudioCopy (state, *track, clip, secondPosition);
}

void setAudioClipStart (tracktion::WaveAudioClip& clip, double startBeats)
{
    const auto beatsPerSecond = beatsPerSecondAt (clip);
    const auto delta = startBeats - clipSpan (clip).start;
    const auto offset = std::max (0.0, offsetBeats (clip) + delta);

    auto position = clip.getPosition();
    position.time = position.time.withStart (beatsToTime (clip.edit, startBeats));
    position.offset = tracktion::TimeDuration::fromSeconds (offset / beatsPerSecond);
    clip.setPosition (position);
}
} // namespace vibe::model
