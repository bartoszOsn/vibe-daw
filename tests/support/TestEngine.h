#pragma once

// Shared helpers for C++ tests that need a headless engine.

#include "support/ProcessTempRoot.h"
#include "vibe/EngineHost.h"

#include <tracktion_engine/tracktion_engine.h>

#include <functional>
#include <memory>
#include <vector>

namespace vibe::test
{
/** Runs the JUCE message loop for `milliseconds`, so asynchronous work (AsyncUpdater, timers) runs as it
    would between two RPC requests in the real engine. Call on the message thread. */
inline void pumpMessageLoop (int milliseconds = 50)
{
    juce::MessageManager::getInstance()->runDispatchLoopUntil (milliseconds);
}

/** Fills Tracktion's pooled scratch buffers with the value of uninitialised memory in an MSVC debug build
    (0xCDCDCDCD, +173 dBFS as a float). The pool never clears them, but on Linux they often start as zeros, so audio
   code that plays a part it has not written is heard here only after this (T-123). */
inline void fillScratchBuffersWithNoise()
{
    std::vector<std::unique_ptr<tracktion::AudioScratchBuffer>> held; // all at once: each one is another buffer
    for (int i = 0; i < 32; ++i)
    {
        held.push_back (std::make_unique<tracktion::AudioScratchBuffer> (2, 41000));
        for (int ch = 0; ch < 2; ++ch)
            juce::FloatVectorOperations::fill (held.back()->buffer.getWritePointer (ch), -431602080.0f, 41000);
    }
}

/** A temporary folder that is deleted (recursively) when this object goes out of scope. It lives in this test
    process's private temp root (ProcessTempRoot.h), so concurrent test processes never pick the same folder. */
class TempDir final
{
public:
    TempDir()
        : folder (processTempRoot().getNonexistentChildFile ("tmp-", {}, false))
    {
        folder.createDirectory();
    }

    ~TempDir() { folder.deleteRecursively(); }

    TempDir (const TempDir&) = delete;
    TempDir& operator= (const TempDir&) = delete;

    [[nodiscard]] const juce::File& path() const noexcept { return folder; }
    [[nodiscard]] juce::File file (const juce::String& name) const { return folder.getChildFile (name); }

private:
    juce::File folder;
};

/**
    JUCE initialisation + headless vibe::EngineHost whose settings live in a temporary folder
    (nothing is written to the user's real settings or the repository).
    Construct it on the test thread, which becomes the JUCE message thread.
*/
class TestEngine final
{
public:
    /** `audioDevice`: AudioDeviceMode::nullRealtime plays in real time, as `vibe-engine --headless`. */
    explicit TestEngine (AudioDeviceMode audioDevice = AudioDeviceMode::none)
        : host (makeOptions (settings, audioDevice, {}))
    {
    }

    /** An engine whose UIBehaviour is a (test) plugin editor host (T-044), like the desktop app's. */
    TestEngine (AudioDeviceMode audioDevice, std::function<std::unique_ptr<model::PluginEditorHost>()> pluginEditorHost)
        : host (makeOptions (settings, audioDevice, std::move (pluginEditorHost)))
    {
    }

    TestEngine (const TestEngine&) = delete;
    TestEngine& operator= (const TestEngine&) = delete;

    [[nodiscard]] tracktion::Engine& engine() noexcept { return host.engine(); }
    [[nodiscard]] EngineHost& engineHost() noexcept { return host; }
    [[nodiscard]] const TempDir& tempDir() const noexcept { return scratch; }

private:
    static EngineHostOptions makeOptions (const TempDir& dir, AudioDeviceMode audioDevice,
                                          std::function<std::unique_ptr<model::PluginEditorHost>()> pluginEditorHost)
    {
        EngineHostOptions options;
        options.pluginEditorHost = std::move (pluginEditorHost);
        options.applicationName = "VibeDAWTests";
        options.settingsDirectory = dir.path();
        options.audioDevice = audioDevice;
        return options;
    }

    // Declaration order matters: JUCE first, engine last (destroyed first).
    juce::ScopedJuceInitialiser_GUI juceInit;
    TempDir settings;
    TempDir scratch;
    EngineHost host;
};
} // namespace vibe::test
