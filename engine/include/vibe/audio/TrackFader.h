#pragma once

#include "vibe/audio/LevelMeter.h"
#include "vibe/audio/SignalTap.h"

#include <tracktion_engine/tracktion_engine.h>

#include <atomic>
#include <memory>

namespace vibe::audio
{
/** Left and right gain of a fader setting (see TrackFaderPlugin). */
struct StereoGain
{
    float left = 1.0f;
    float right = 1.0f;
};

/** T-150: gets the signal behind a fader in an offline render, block by block, on the threads that render. Not used in
    playback, so it may allocate; one fader calls it from one thread at a time. */
class RenderTap
{
public:
    RenderTap() = default;
    virtual ~RenderTap() = default;
    RenderTap (const RenderTap&) = delete;
    RenderTap& operator= (const RenderTap&) = delete;

    /** `startSeconds`: where the block belongs in the song (the latency in front of the fader is taken off). */
    virtual void process (const float* left, const float* right, int numSamples, double startSeconds) = 0;
};

/**
    The track fader (T-047): volume in dB and a constant-power pan, the last plugin of every arrangement track.

    Volume: gain = 10^(volumeDb / 20) for volumeDb in (-100, +6]; -100 dB (minVolumeDb) means -inf, gain 0.
    0 dB is exactly unity.

    Pan law (constant power, unity at the centre): with theta = (pan + 1) * pi / 4,
        left  = sqrt(2) * cos(theta),   right = sqrt(2) * sin(theta).
    Centre (pan 0) is exactly 1 / 1 (0 dB on both channels, so a centred track passes its signal unchanged);
    left^2 + right^2 = 2 for every pan; hard left (-1) is sqrt(2) / 0 (+3.01 dB / silent), hard right the
    mirror image. Tracktion's VolumeAndPanPlugin has no such law (its laws are linear, which is +6 dB at the
    sides, or -2.5..-6 dB at the centre) and its parameters are not undoable when set through
    AutomatableParameter, so Vibe has its own plugin.

    State: properties volumeDbProperty() / panProperty() on the plugin's ValueTree (saved with the Edit). Change
    them with setVolumeDb() / setPan(), which record an undo action in the Edit's UndoManager; the audio thread
    only reads atomics that a ValueTree listener updates (so undo/redo and loading take effect too).

    Changes are ramped over smoothingSeconds during playback (no zipper noise); a (re)initialised plugin, e.g. at
    the start of an offline render, starts at the target gains. While both gains are exactly 1 and no ramp runs,
    the buffer is not touched (bit-exact pass-through). Channels beyond the first two get the volume gain only.

    Automation (T-077): volume and pan can be automated with Tracktion automation curves on two automatable
    parameters of the plugin, volumeParameter() (Tracktion fader position 0..1, volumeFaderPositionToDB(): 0 = -inf,
    1 = +6 dB, the same scale as Tracktion's send and master volume parameters) and panParameter() (-1..1). These
    parameters only carry the curves: they are not attached to the stored volume and pan, which automation never
    changes. While a parameter's curve has points and is not bypassed (updateAutomationState()), the audio thread
    takes that value from the parameter instead of the stored one: from the value Tracktion sets at the start of the
    block to the curve's value at the end of the block (asked for with updateFromAutomationSources), as a linear gain
    ramp over the block, so the gain follows the curve within a block without smoothing lag. A block that does not
    continue where the previous automated block ended (loop wrap, play head jump), or follows a block without
    automation, ramps from the gains last applied instead, so the gain never jumps.

    Metering (T-050): every block the track outputs in live playback is fed, after the fader gains, to meter()
    (post-fader track meter; offline renders are not metered). A muted track's devices are not processed, so its
    meter reads silence. signalTap() gets the same blocks while a client watches the track (T-127).

    Threading: applyToBuffer() does not allocate, lock, log or do I/O.
*/
class TrackFaderPlugin final : public tracktion::Plugin
{
public:
    explicit TrackFaderPlugin (tracktion::PluginCreationInfo info);
    ~TrackFaderPlugin() override;

    TrackFaderPlugin (const TrackFaderPlugin&) = delete;
    TrackFaderPlugin& operator= (const TrackFaderPlugin&) = delete;

    /** Plugin type stored in the Edit ("vibeFader"). */
    static const char* xmlTypeName;
    static const char* getPluginName() { return "Fader"; }

    /** A PLUGIN ValueTree for a new fader at 0 dB, centre. */
    [[nodiscard]] static juce::ValueTree create();

    static constexpr float minVolumeDb = -100.0f; ///< Means -inf (silence).
    static constexpr float maxVolumeDb = 6.0f;
    static constexpr double smoothingSeconds = 0.05;

    [[nodiscard]] static const juce::Identifier& volumeDbProperty();
    [[nodiscard]] static const juce::Identifier& panProperty();

    /** Gains for a volume (clamped to minVolumeDb..maxVolumeDb) and pan (clamped to -1..1); see the class
        comment. */
    [[nodiscard]] static StereoGain gainsFor (float volumeDb, float pan) noexcept;

    [[nodiscard]] float getVolumeDb() const;
    [[nodiscard]] float getPan() const;

    /** Message thread. Record an undo action in `undoManager` (none if the value is unchanged). */
    void setVolumeDb (float volumeDb, juce::UndoManager* undoManager);
    void setPan (float pan, juce::UndoManager* undoManager);

    juce::String getName() const override { return getPluginName(); }
    juce::String getPluginType() override { return xmlTypeName; }
    juce::String getShortName (int) override { return getPluginName(); }
    juce::String getSelectableDescription() override { return getPluginName(); }

    bool takesMidiInput() override { return false; }
    bool takesAudioInput() override { return true; }
    bool isSynth() override { return false; }
    bool producesAudioWhenNoAudioInput() override { return false; }
    bool canBeAddedToRack() override { return false; }
    int getNumOutputChannelsGivenInputs (int numInputs) override { return juce::jmax (2, numInputs); }

    void initialise (const tracktion::PluginInitialisationInfo& info) override;
    void deinitialise() override;
    void reset() override;
    void applyToBuffer (const tracktion::PluginRenderContext& context) override;
    void restorePluginStateFromValueTree (const juce::ValueTree& source) override;

    /** Automation carriers (see the class comment); never null. */
    [[nodiscard]] tracktion::AutomatableParameter& volumeParameter() const noexcept { return *volumeParam; }
    [[nodiscard]] tracktion::AutomatableParameter& panParameter() const noexcept { return *panParam; }

    /** Parameter ids of volumeParameter() / panParameter() (their curves are stored under these ids). */
    static constexpr const char* volumeParameterId = "volume";
    static constexpr const char* panParameterId = "pan";

    /** Message thread: re-reads whether volume and pan automation is active (a curve with points that is not
        bypassed) for the audio thread. Call after changing a curve (model::refreshAutomation does). */
    void updateAutomationState();

    /** The post-fader level meter of the track (read it from any thread). */
    [[nodiscard]] const LevelMeter& meter() const noexcept { return levelMeter; }

    /** The track's post-fader signal for its live spectrum (T-127); never null. */
    [[nodiscard]] const std::shared_ptr<SignalTap>& signalTap() const noexcept { return liveTap; }

    /** T-150: message thread, on a render copy before its graph is built. `tap` must outlive the render. */
    void setRenderTap (RenderTap* tap) noexcept { renderTap = tap; }

private:
    void applyGains (const tracktion::PluginRenderContext& context) noexcept;
    void applyAutomatedGains (const tracktion::PluginRenderContext& context, bool volumeAutomated,
                              bool panAutomated) noexcept;

    void valueTreePropertyChanged (juce::ValueTree& tree, const juce::Identifier& property) override;
    void updateTargets() noexcept;

    // Message thread.
    juce::CachedValue<float> volumeDb;
    juce::CachedValue<float> pan;

    // Automation carriers (owned by the plugin's parameter list as well).
    tracktion::AutomatableParameter::Ptr volumeParam;
    tracktion::AutomatableParameter::Ptr panParam;

    // Written on the message thread, read on the audio thread.
    std::atomic<bool> volumeAutomated{false};
    std::atomic<bool> panAutomated{false};
    std::atomic<float> targetVolumeDb{0.0f};
    std::atomic<float> targetPan{0.0f};
    std::atomic<float> targetLeft{1.0f};
    std::atomic<float> targetRight{1.0f};
    std::atomic<float> targetVolume{1.0f};
    std::atomic<bool> resetRequested{true};
    std::atomic<double> requestedSampleRate{44100.0};

    // Audio thread only.
    double automatedBlockEnd = -1.0; ///< edit time (s) where the last automated block ended; -1: none
    juce::SmoothedValue<float> gainLeft{1.0f};
    juce::SmoothedValue<float> gainRight{1.0f};
    juce::SmoothedValue<float> gainOther{1.0f};

    RenderTap* renderTap = nullptr; ///< only ever set in a render copy

    // Written on the audio thread, read anywhere.
    LevelMeter levelMeter;
    const std::shared_ptr<SignalTap> liveTap = std::make_shared<SignalTap> (SignalTap::Signals::output);
};
} // namespace vibe::audio
