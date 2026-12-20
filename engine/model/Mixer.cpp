#include "vibe/model/Mixer.h"

#include "vibe/audio/TrackFader.h"

#include <stdexcept>

namespace vibe::model
{
audio::TrackFaderPlugin* findFader (tracktion::AudioTrack& track)
{
    return track.pluginList.findFirstPluginOfType<audio::TrackFaderPlugin>();
}

audio::TrackFaderPlugin& ensureFader (tracktion::AudioTrack& track)
{
    if (auto* fader = findFader (track))
        return *fader;

    auto plugin = track.edit.getPluginCache().createNewPlugin (audio::TrackFaderPlugin::create());
    if (plugin == nullptr)
        throw std::runtime_error ("Tracktion could not create the track fader");

    track.pluginList.insertPlugin (plugin, -1, nullptr);
    auto* fader = findFader (track);
    if (fader == nullptr)
        throw std::runtime_error ("Tracktion did not add the fader to the track (plugin limit reached?)");
    return *fader;
}

float trackVolumeDb (tracktion::AudioTrack& track)
{
    const auto* fader = findFader (track);
    return fader != nullptr ? fader->getVolumeDb() : 0.0f;
}

float trackPan (tracktion::AudioTrack& track)
{
    const auto* fader = findFader (track);
    return fader != nullptr ? fader->getPan() : 0.0f;
}

void setTrackVolumeDb (tracktion::AudioTrack& track, float volumeDb)
{
    if (findFader (track) == nullptr && juce::exactlyEqual (volumeDb, 0.0f))
        return; // no fader = 0 dB already
    ensureFader (track).setVolumeDb (volumeDb, &track.edit.getUndoManager());
}

void setTrackPan (tracktion::AudioTrack& track, float pan)
{
    if (findFader (track) == nullptr && juce::exactlyEqual (pan, 0.0f))
        return; // no fader = centre already
    ensureFader (track).setPan (pan, &track.edit.getUndoManager());
}

bool isTrackMuted (const tracktion::AudioTrack& track)
{
    return track.isMuted (false);
}

bool isTrackSoloed (const tracktion::AudioTrack& track)
{
    return track.isSolo (false);
}

void setTrackMuted (tracktion::AudioTrack& track, bool muted)
{
    // Tracktion's AudioTrack::setMute() writes without undo; Edit updates audibility on the property change.
    if (isTrackMuted (track) != muted)
        track.state.setProperty (tracktion::IDs::mute, muted, &track.edit.getUndoManager());
}

void setTrackSoloed (tracktion::AudioTrack& track, bool soloed)
{
    if (isTrackSoloed (track) != soloed)
        track.state.setProperty (tracktion::IDs::solo, soloed, &track.edit.getUndoManager());
}
} // namespace vibe::model
