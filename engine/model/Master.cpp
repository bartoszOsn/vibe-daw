#include "vibe/model/Master.h"

#include "vibe/audio/AutomationState.h"
#include "vibe/audio/TrackFader.h"
#include "vibe/model/Automation.h"
#include "vibe/model/Devices.h"
#include "vibe/model/Mixer.h"

#include <cmath>
#include <stdexcept>

namespace vibe::model
{
namespace
{
tracktion::VolumeAndPanPlugin& masterVolumePlugin (tracktion::Edit& edit)
{
    auto plugin = edit.getMasterVolumePlugin();
    if (plugin == nullptr)
        throw std::runtime_error ("The Edit has no master volume plugin");
    return *plugin;
}

/** Tracktion fader position of a level in dB; -100 dB (and below) is 0 = -inf. */
float faderPositionFor (float volumeDb)
{
    const auto clamped =
        juce::jlimit (audio::TrackFaderPlugin::minVolumeDb, audio::TrackFaderPlugin::maxVolumeDb, volumeDb);
    return clamped <= audio::TrackFaderPlugin::minVolumeDb ? 0.0f : tracktion::decibelsToVolumeFaderPosition (clamped);
}

/** Rounds `value` to 1 / `scale`, as track values are reported (Tracks.cpp). */
double roundTo (float value, double scale)
{
    return std::round (static_cast<double> (value) * scale) / scale + 0.0; // + 0.0: no -0
}
} // namespace

bool isMasterId (std::string_view trackId) noexcept
{
    return trackId == masterId;
}

float masterVolumeDb (tracktion::Edit& edit)
{
    // The stored value (follows undo at once), not the parameter that MasterVolumeSync updates.
    return tracktion::volumeFaderPositionToDB (masterVolumePlugin (edit).volume.get());
}

float masterPan (tracktion::Edit& edit)
{
    const auto* fader = findFader (edit.getMasterPluginList());
    return fader != nullptr ? fader->getPan() : 0.0f;
}

void setMasterVolumeDb (tracktion::Edit& edit, float volumeDb, ChangeMode mode)
{
    auto& plugin = masterVolumePlugin (edit);
    const auto position = faderPositionFor (volumeDb);
    if (juce::exactlyEqual (plugin.volume.get(), position))
        return;
    // Written on the state (with undo) instead of through volParam, whose setParameter() writes without undo.
    // T-077: setStoredValue keeps an automated parameter's explicit value. T-101: live (gesture) writes are made
    // outside the undo history.
    audio::setStoredValue (*plugin.volParam, plugin.volume, position, undoManagerFor (edit, mode));
}

void setMasterPan (tracktion::Edit& edit, float pan, ChangeMode mode)
{
    auto& plugins = edit.getMasterPluginList();
    if (findFader (plugins) == nullptr && juce::exactlyEqual (pan, 0.0f))
        return; // no fader = centre already
    ensureFader (plugins).setPan (pan, undoManagerFor (edit, mode));
}

StoredValue masterVolumeValue (tracktion::Edit& edit)
{
    auto& plugin = masterVolumePlugin (edit);
    return StoredValue{plugin.state, tracktion::IDs::volume, plugin.volume.getDefault(), true};
}

schema::Master toSchemaMaster (tracktion::Edit& edit)
{
    schema::Master result;
    result.id = std::string (masterId);
    result.devices = deviceList (edit.getMasterPluginList());
    result.volumeDb = roundTo (masterVolumeDb (edit), 1.0e4);
    result.pan = roundTo (masterPan (edit), 1.0e4);
    result.automation = automationSummary (edit, nullptr);
    return result;
}

MasterVolumeSync::MasterVolumeSync (tracktion::Edit& edit)
    : plugin (edit.getMasterVolumePlugin())
    , state (plugin != nullptr ? plugin->state : juce::ValueTree{})
{
    // Store the volume explicitly (outside the undo history; a new Edit leaves it at the default by omitting it).
    // Otherwise undoing the first change would remove the property, and the parameter update below would then
    // write the default back through the UndoManager while it is undoing (CachedValue rewrites a defaulted value).
    if (plugin != nullptr && !state.hasProperty (tracktion::IDs::volume))
        state.setProperty (tracktion::IDs::volume, plugin->volume.get(), nullptr);
    state.addListener (this);
}

MasterVolumeSync::~MasterVolumeSync()
{
    state.removeListener (this);
}

void MasterVolumeSync::valueTreePropertyChanged (juce::ValueTree& tree, const juce::Identifier& property)
{
    // Tracktion's attached parameter does not take stored values over by itself (they could come from automation
    // or modifiers). T-077: values written back by automation are put back (AutomationState.h).
    if (tree == state && property == tracktion::IDs::volume && plugin != nullptr)
        audio::storedValueChanged (*plugin->volParam, plugin->volume);
}
} // namespace vibe::model
