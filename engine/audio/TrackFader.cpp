#include "vibe/audio/TrackFader.h"

#include <algorithm>
#include <cmath>

namespace vibe::audio
{
const char* TrackFaderPlugin::xmlTypeName = "vibeFader";

const juce::Identifier& TrackFaderPlugin::volumeDbProperty()
{
    static const juce::Identifier id ("vibeVolumeDb");
    return id;
}

const juce::Identifier& TrackFaderPlugin::panProperty()
{
    static const juce::Identifier id ("vibePan");
    return id;
}

juce::ValueTree TrackFaderPlugin::create()
{
    juce::ValueTree state (tracktion::IDs::PLUGIN);
    state.setProperty (tracktion::IDs::type, xmlTypeName, nullptr);
    return state;
}

StereoGain TrackFaderPlugin::gainsFor (float volumeDb, float pan) noexcept
{
    // NaN counts as the lowest volume / the centre.
    const auto db = std::isnan (volumeDb) ? minVolumeDb : std::clamp (volumeDb, minVolumeDb, maxVolumeDb);
    const auto p = std::isnan (pan) ? 0.0f : std::clamp (pan, -1.0f, 1.0f);

    const auto volume = db <= minVolumeDb ? 0.0 : std::pow (10.0, static_cast<double> (db) / 20.0);

    // Exact values at the centre and the sides, so a centred track passes its signal bit for bit and a hard-panned
    // side is digital silence (cos(pi/2) is not exactly 0 in floating point).
    double left = 1.0;
    double right = 1.0;
    if (p <= -1.0f)
    {
        left = juce::MathConstants<double>::sqrt2;
        right = 0.0;
    }
    else if (p >= 1.0f)
    {
        left = 0.0;
        right = juce::MathConstants<double>::sqrt2;
    }
    else if (p != 0.0f)
    {
        const auto theta = (static_cast<double> (p) + 1.0) * juce::MathConstants<double>::pi / 4.0;
        left = juce::MathConstants<double>::sqrt2 * std::cos (theta);
        right = juce::MathConstants<double>::sqrt2 * std::sin (theta);
    }

    return StereoGain{static_cast<float> (volume * left), static_cast<float> (volume * right)};
}

TrackFaderPlugin::TrackFaderPlugin (tracktion::PluginCreationInfo info)
    : tracktion::Plugin (info)
{
    volumeDb.referTo (state, volumeDbProperty(), getUndoManager(), 0.0f);
    pan.referTo (state, panProperty(), getUndoManager(), 0.0f);
    updateTargets();
}

TrackFaderPlugin::~TrackFaderPlugin()
{
    notifyListenersOfDeletion();
}

float TrackFaderPlugin::getVolumeDb() const
{
    return std::clamp (volumeDb.get(), minVolumeDb, maxVolumeDb);
}

float TrackFaderPlugin::getPan() const
{
    return std::clamp (pan.get(), -1.0f, 1.0f);
}

void TrackFaderPlugin::setVolumeDb (float newVolumeDb, juce::UndoManager* undoManager)
{
    const auto value = std::clamp (newVolumeDb, minVolumeDb, maxVolumeDb);
    if (!juce::exactlyEqual (volumeDb.get(), value))
        volumeDb.setValue (value, undoManager);
}

void TrackFaderPlugin::setPan (float newPan, juce::UndoManager* undoManager)
{
    const auto value = std::clamp (newPan, -1.0f, 1.0f);
    if (!juce::exactlyEqual (pan.get(), value))
        pan.setValue (value, undoManager);
}

void TrackFaderPlugin::updateTargets() noexcept
{
    const auto gains = gainsFor (volumeDb.get(), pan.get());
    targetLeft.store (gains.left);
    targetRight.store (gains.right);
    targetVolume.store (gainsFor (volumeDb.get(), 0.0f).left);
}

void TrackFaderPlugin::valueTreePropertyChanged (juce::ValueTree& tree, const juce::Identifier& property)
{
    if (tree == state && (property == volumeDbProperty() || property == panProperty()))
    {
        // CachedValue listens to the same tree; make sure it already holds the new value.
        volumeDb.forceUpdateOfCachedValue();
        pan.forceUpdateOfCachedValue();
        updateTargets();
    }
    tracktion::Plugin::valueTreePropertyChanged (tree, property);
}

void TrackFaderPlugin::restorePluginStateFromValueTree (const juce::ValueTree& source)
{
    tracktion::copyPropertiesToCachedValues (source, volumeDb, pan);
    updateTargets();
}

void TrackFaderPlugin::initialise (const tracktion::PluginInitialisationInfo& info)
{
    requestedSampleRate.store (info.sampleRate);
    resetRequested.store (true);
}

void TrackFaderPlugin::deinitialise()
{
    resetRequested.store (true);
}

void TrackFaderPlugin::reset()
{
    resetRequested.store (true);
}

void TrackFaderPlugin::applyToBuffer (const tracktion::PluginRenderContext& context)
{
    if (context.destBuffer == nullptr || context.bufferNumSamples <= 0)
        return;

    SCOPED_REALTIME_CHECK

    applyGains (context);

    // T-050: post-fader meter, live playback only (an offline render runs faster than real time).
    if (!context.isRendering)
        levelMeter.process (*context.destBuffer, context.bufferStartSample, context.bufferNumSamples,
                            requestedSampleRate.load());
}

void TrackFaderPlugin::applyGains (const tracktion::PluginRenderContext& context) noexcept
{
    const auto left = targetLeft.load();
    const auto right = targetRight.load();
    const auto volume = targetVolume.load();

    if (resetRequested.exchange (false))
    {
        // A fresh start (e.g. an offline render) begins at the current setting, without a ramp.
        const auto rate = requestedSampleRate.load();
        for (auto* gain : {&gainLeft, &gainRight, &gainOther})
            gain->reset (rate > 0.0 ? rate : 44100.0, smoothingSeconds);
        gainLeft.setCurrentAndTargetValue (left);
        gainRight.setCurrentAndTargetValue (right);
        gainOther.setCurrentAndTargetValue (volume);
    }
    else
    {
        gainLeft.setTargetValue (left);
        gainRight.setTargetValue (right);
        gainOther.setTargetValue (volume);
    }

    const auto unity = [] (const juce::SmoothedValue<float>& gain)
    { return !gain.isSmoothing() && juce::exactlyEqual (gain.getTargetValue(), 1.0f); };
    if (unity (gainLeft) && unity (gainRight) && unity (gainOther))
        return; // bit-exact pass-through

    auto& buffer = *context.destBuffer;
    const auto start = context.bufferStartSample;
    const auto numSamples = context.bufferNumSamples;
    const auto numChannels = buffer.getNumChannels();

    // Each SmoothedValue advances exactly once per block, whatever the channel count.
    if (numChannels >= 2)
    {
        gainLeft.applyGain (buffer.getWritePointer (0, start), numSamples);
        gainRight.applyGain (buffer.getWritePointer (1, start), numSamples);
    }
    else
    {
        gainLeft.skip (numSamples);
        gainRight.skip (numSamples);
    }

    if (numChannels == 2)
    {
        gainOther.skip (numSamples);
        return;
    }

    // Mono or more than two channels: volume only (no pan) on the channels not handled above.
    const auto firstOther = numChannels >= 2 ? 2 : 0;
    for (int channel = firstOther; channel < numChannels; ++channel)
    {
        auto copy = gainOther; // same ramp on every channel
        copy.applyGain (buffer.getWritePointer (channel, start), numSamples);
    }
    gainOther.skip (numSamples);
}
} // namespace vibe::audio
