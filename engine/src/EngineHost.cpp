#include "vibe/EngineHost.h"

#include "vibe/EngineInfo.h"

namespace vibe
{
namespace
{
/** Never opens an audio/MIDI device on its own; device setup is explicit (later tasks). */
struct HeadlessEngineBehaviour final : tracktion::EngineBehaviour
{
    bool autoInitialiseDeviceManager() override { return false; }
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
}

EngineHost::~EngineHost()
{
    JUCE_ASSERT_MESSAGE_THREAD
    trackEngine.reset();
}
} // namespace vibe
