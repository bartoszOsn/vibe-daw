#include "vibe/model/Mixer.h"

#include "vibe/audio/InstrumentLayers.h"
#include "vibe/audio/TrackFader.h"

#include <cmath>
#include <stdexcept>

namespace vibe::model
{
audio::TrackFaderPlugin* findFader (tracktion::PluginList& plugins)
{
    return plugins.findFirstPluginOfType<audio::TrackFaderPlugin>();
}

audio::TrackFaderPlugin* findFader (tracktion::Track& track)
{
    return findFader (track.pluginList);
}

audio::TrackFaderPlugin& ensureFader (tracktion::PluginList& plugins)
{
    if (auto* fader = findFader (plugins))
        return *fader;

    auto plugin = plugins.getEdit().getPluginCache().createNewPlugin (audio::TrackFaderPlugin::create());
    if (plugin == nullptr)
        throw std::runtime_error ("Tracktion could not create the fader");

    plugins.insertPlugin (plugin, -1, nullptr);
    auto* fader = findFader (plugins);
    if (fader == nullptr)
        throw std::runtime_error ("Tracktion did not add the fader (plugin limit reached?)");
    return *fader;
}

audio::TrackFaderPlugin& ensureFader (tracktion::Track& track)
{
    return ensureFader (track.pluginList);
}

float trackVolumeDb (tracktion::Track& track)
{
    const auto* fader = findFader (track);
    return fader != nullptr ? fader->getVolumeDb() : 0.0f;
}

float trackPan (tracktion::Track& track)
{
    const auto* fader = findFader (track);
    return fader != nullptr ? fader->getPan() : 0.0f;
}

double reportedMixerValue (float value)
{
    return std::round (static_cast<double> (value) * 1.0e4) / 1.0e4 + 0.0; // + 0.0: no -0
}

void setTrackVolumeDb (tracktion::Track& track, float volumeDb, ChangeMode mode)
{
    if (findFader (track) == nullptr && juce::exactlyEqual (volumeDb, 0.0f))
        return; // no fader = 0 dB already
    ensureFader (track).setVolumeDb (volumeDb, undoManagerFor (track.edit, mode));
}

void setTrackPan (tracktion::Track& track, float pan, ChangeMode mode)
{
    if (findFader (track) == nullptr && juce::exactlyEqual (pan, 0.0f))
        return; // no fader = centre already
    ensureFader (track).setPan (pan, undoManagerFor (track.edit, mode));
}

StoredValue faderVolumeValue (audio::TrackFaderPlugin& fader)
{
    return StoredValue{fader.state, audio::TrackFaderPlugin::volumeDbProperty()};
}

StoredValue faderPanValue (audio::TrackFaderPlugin& fader)
{
    return StoredValue{fader.state, audio::TrackFaderPlugin::panProperty()};
}

bool isTrackMuted (const tracktion::Track& track)
{
    return track.isMuted (false);
}

bool isTrackSoloed (const tracktion::Track& track)
{
    if (audio::isInstrumentLayer (track))
        return track.state.getProperty (audio::layerSoloProperty(), false);
    return track.isSolo (false);
}

void setTrackMuted (tracktion::Track& track, bool muted)
{
    // Tracktion's setMute() writes without undo; Edit updates audibility on the property change.
    if (isTrackMuted (track) != muted)
        track.state.setProperty (tracktion::IDs::mute, muted, &track.edit.getUndoManager());
}

void setTrackSoloed (tracktion::Track& track, bool soloed)
{
    if (isTrackSoloed (track) != soloed)
        track.state.setProperty (audio::isInstrumentLayer (track) ? audio::layerSoloProperty() : tracktion::IDs::solo,
                                 soloed, &track.edit.getUndoManager());
}
} // namespace vibe::model
