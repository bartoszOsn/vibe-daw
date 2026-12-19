#include "vibe/EngineHost.h"

#include "vibe/EngineInfo.h"
#include "vibe/audio/BuiltinSynth.h"
#include "vibe/audio/NullAudioDevice.h"

#include <cmath>
#include <string>

namespace vibe
{
namespace
{
/** Never opens an audio/MIDI device on its own and never offers system audio devices; device setup is
    explicit (EngineHost::openNullRealtimeDevice). A beat is always a quarter note. */
struct HeadlessEngineBehaviour final : tracktion::EngineBehaviour
{
    bool autoInitialiseDeviceManager() override { return false; }
    bool addSystemAudioIODeviceTypes() override { return false; }
    // Commands count positions and tempo in quarter notes whatever the time signature (as Ableton Live does;
    // ADR-021). Tracktion's default makes a beat the time signature's denominator (an eighth note in 6/8).
    bool lengthOfOneBeatDependsOnTimeSignature() override { return false; }
};

/** Property storage that keeps settings in a caller-chosen folder (or the platform default). */
class VibePropertyStorage final : public tracktion::PropertyStorage
{
public:
    VibePropertyStorage (const juce::String& appName, juce::File folder)
        : tracktion::PropertyStorage (appName)
        , settingsFolder (std::move (folder))
    {
    }

    juce::File getAppPrefsFolder() override
    {
        if (settingsFolder == juce::File())
            return tracktion::PropertyStorage::getAppPrefsFolder();

        if (!settingsFolder.isDirectory())
            settingsFolder.createDirectory();

        return settingsFolder;
    }

    juce::String getApplicationVersion() override { return vibe::versionString(); }

private:
    juce::File settingsFolder;
};
} // namespace

EngineHost::EngineHost (EngineHostOptions options)
{
    JUCE_ASSERT_MESSAGE_THREAD

    trackEngine = std::make_unique<tracktion::Engine> (
        std::make_unique<VibePropertyStorage> (juce::String (options.applicationName), options.settingsDirectory),
        std::make_unique<tracktion::UIBehaviour>(), std::make_unique<HeadlessEngineBehaviour>());

    // Vibe's own built-in devices (T-017), so Edits can create and load them like Tracktion's internal plugins.
    trackEngine->getPluginManager().createBuiltInType<audio::BuiltinSynthPlugin>();

    if (options.audioDevice == AudioDeviceMode::nullRealtime)
        openNullRealtimeDevice (options.sampleRate, options.bufferSize);
}

void EngineHost::openNullRealtimeDevice (double sampleRate, int bufferSize)
{
    auto& trackDeviceManager = trackEngine->getDeviceManager();
    auto& audioDeviceManager = trackDeviceManager.deviceManager;

    // Let the AudioDeviceManager create its (here: no) system types first, so ours is added to the list
    // instead of suppressing it.
    audioDeviceManager.getAvailableDeviceTypes();
    audioDeviceManager.addAudioDeviceType (std::make_unique<audio::NullRealtimeAudioIODeviceType>());

    // No inputs (no live input yet), stereo output. Stored device settings are overridden below.
    trackDeviceManager.initialise (0, 2);

    audioDeviceManager.setCurrentAudioDeviceType (audio::nullDeviceTypeName, true);

    juce::AudioDeviceManager::AudioDeviceSetup setup;
    setup.outputDeviceName = audio::nullDeviceName;
    setup.inputDeviceName = {};
    setup.sampleRate = sampleRate;
    setup.bufferSize = bufferSize;
    setup.useDefaultInputChannels = false;
    setup.inputChannels.clear();
    setup.useDefaultOutputChannels = false;
    setup.outputChannels.clear();
    setup.outputChannels.setRange (0, 2, true);

    const auto error = audioDeviceManager.setAudioDeviceSetup (setup, true);
    deviceError = error.toStdString();

    if (auto* device = nullAudioDevice(); deviceError.empty())
    {
        if (device == nullptr)
            deviceError = "the null audio device did not open";
        else if (std::abs (device->getCurrentSampleRate() - sampleRate) > 1.0e-6 ||
                 device->getCurrentBufferSizeSamples() != bufferSize)
            deviceError = "unsupported null device setup " + std::to_string (sampleRate) + " Hz / " +
                          std::to_string (bufferSize) + " samples";
    }

    if (deviceError.empty())
        deviceMode = AudioDeviceMode::nullRealtime;
}

audio::NullRealtimeAudioIODevice* EngineHost::nullAudioDevice() noexcept
{
    return audio::asNullRealtimeDevice (trackEngine->getDeviceManager().deviceManager.getCurrentAudioDevice());
}

EngineHost::~EngineHost()
{
    JUCE_ASSERT_MESSAGE_THREAD
    trackEngine.reset();
}
} // namespace vibe
