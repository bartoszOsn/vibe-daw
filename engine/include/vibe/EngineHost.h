#pragma once

#include <tracktion_engine/tracktion_engine.h>

#include <memory>
#include <string>

namespace vibe
{
/** Options for constructing an EngineHost. */
struct EngineHostOptions
{
    /** Application name; also the name of the default settings folder. */
    std::string applicationName = "VibeDAW";

    /** Folder for Tracktion's settings and caches. If empty, the platform default is used
        (e.g. ~/.config/<applicationName> on Linux). Tests pass a temporary folder here. */
    juce::File settingsDirectory;
};

/**
    Owns the tracktion::Engine for the lifetime of the process (or of a test).

    Headless behaviour: no audio or MIDI device is opened automatically and no UI is shown,
    so the engine works on machines without an audio device or display (CI, tests). Offline
    rendering (vibe::renderToWav) works without a device.

    Requirements: JUCE must be initialised (juce::ScopedJuceInitialiser_GUI) and the host must be
    created, used and destroyed on the JUCE message thread. Edits created from engine() must be
    destroyed before the host.
*/
class EngineHost final
{
public:
    explicit EngineHost (EngineHostOptions options = {});
    ~EngineHost();

    EngineHost (const EngineHost&) = delete;
    EngineHost& operator= (const EngineHost&) = delete;

    [[nodiscard]] tracktion::Engine& engine() noexcept { return *trackEngine; }

    /** True when the engine runs without an automatically opened audio device. Always true for now. */
    [[nodiscard]] bool isHeadless() const noexcept { return true; }

private:
    std::unique_ptr<tracktion::Engine> trackEngine;
};
} // namespace vibe
