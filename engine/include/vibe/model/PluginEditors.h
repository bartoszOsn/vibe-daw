#pragma once

#include <tracktion_engine/tracktion_engine.h>

#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace vibe::model
{
/**
    Plugin editor windows (T-044): device.openEditor / device.closeEditor.

    The engine itself never shows a window. A host that can (the desktop app) gives the engine a PluginEditorHost
    as its Tracktion UIBehaviour (EngineHostOptions::pluginEditorHost); Tracktion then asks it for a window in
    UIBehaviour::createPluginWindow (Plugin::WindowState) and owns the window in the plugin's PluginWindowState.
    Tracktion closes that window when the plugin leaves its chain (device.remove, undoing device.add*), when its
    track is deleted, and when the Edit is destroyed (project.new / project.open, shutdown). A headless engine
    keeps Tracktion's default UIBehaviour, so pluginEditorHost() is nullptr and the commands fail with
    not_supported.

    Which devices have an editor: VST3 devices whose plugin is loaded (a plugin without its own GUI gets a
    generic editor from the host). Built-in devices have none (their parameters are edited in Vibe's UI through
    device.setParameter).

    Parameter changes made in an editor window: a plugin reports a user's change as a gesture (VST3
    beginEdit / performEdit / endEdit, seen by the host as juce::AudioProcessorParameter gesture callbacks). A
    ParameterGestureWatcher, owned by the window, reports each finished gesture (value at its start and end) to the
    host's parameter gesture handler, which records it through the command layer as device.setParameter
    (commands::parameterGestureCommand), i.e. one undo step per gesture, saved with the project. Changes a plugin
    makes without a gesture (e.g. its own preset browser) record no undo step; they are saved with the project
    anyway because project.save flushes the plugin state (ADR-063).

    Message thread only.
*/

/** A finished change of one parameter in a plugin's editor window. */
struct ParameterGesture
{
    std::string deviceId;
    std::string parameterId; ///< as in device.listParameters
    float before = 0.0f;     ///< normalized value when the gesture started; under automation the command value (T-211)
    float after = 0.0f;      ///< normalized value when it ended; under automation the last one the plugin reported
};

/**
    The Tracktion UIBehaviour of an engine that can show plugin editor windows. Subclasses implement
    createPluginWindow (for a tracktion::Plugin::WindowState, return a visible top-level window hosting the
    plugin's editor, or nullptr if it cannot) and should own a ParameterGestureWatcher per window that calls
    reportParameterGesture.
*/
class PluginEditorHost : public tracktion::UIBehaviour
{
public:
    using GestureHandler = std::function<void (const ParameterGesture&)>;

    /** Called with every finished editor gesture that changed a value (see above). The desktop app sets it once
        its command layer exists; until then gestures are dropped. */
    void setParameterGestureHandler (GestureHandler handler) { gestureHandler = std::move (handler); }

    /** Passes a finished gesture to the handler, if any. */
    void reportParameterGesture (const ParameterGesture& gesture) const
    {
        if (gestureHandler)
            gestureHandler (gesture);
    }

private:
    GestureHandler gestureHandler;
};

/** The engine's PluginEditorHost, or nullptr if the engine cannot show windows (headless). */
[[nodiscard]] PluginEditorHost* pluginEditorHost (tracktion::Engine& engine) noexcept;

/** Why the device can have no editor window (for the not_supported message), or nullopt if it can. */
[[nodiscard]] std::optional<std::string> editorUnavailableReason (tracktion::Plugin& plugin);

/** Title of the device's editor window: "<track name> - <device name>" ("Master - ..." on the master). */
[[nodiscard]] juce::String editorWindowTitle (tracktion::Plugin& plugin);

/** True if the device's editor window is open. */
[[nodiscard]] bool isEditorOpen (tracktion::Plugin& plugin);

/** Opens the device's editor window, or brings it to the front if it is open. Returns true if the window is open
    afterwards. Precondition: pluginEditorHost() is set and editorUnavailableReason() is nullopt. */
bool openEditor (tracktion::Plugin& plugin);

/** Closes the device's editor window. Returns true if it was open. */
bool closeEditor (tracktion::Plugin& plugin);

/**
    Watches the parameters of a hosted (VST3) device for change gestures from its editor and reports each finished
    gesture whose value changed (see above). Gestures arriving on other threads than the message thread are ignored
    (Tracktion ignores them too). Destroy it before the plugin.
*/
class ParameterGestureWatcher final : private juce::AudioProcessorParameter::Listener
{
public:
    using Callback = std::function<void (const ParameterGesture&)>;

    ParameterGestureWatcher (tracktion::Plugin& plugin, Callback onGestureEnd);
    ~ParameterGestureWatcher() override;

    ParameterGestureWatcher (const ParameterGestureWatcher&) = delete;
    ParameterGestureWatcher& operator= (const ParameterGestureWatcher&) = delete;

private:
    struct Watched
    {
        std::string id;
        juce::AudioProcessorParameter* parameter = nullptr;
        std::optional<float> gestureStart;
        std::optional<float> lastReported; ///< during a gesture: the last value from the plugin, not from automation
    };

    [[nodiscard]] Watched* findWatched (int parameterIndex);

    void parameterValueChanged (int parameterIndex, float newValue) override;
    void parameterGestureChanged (int parameterIndex, bool gestureIsStarting) override;

    tracktion::Plugin& plugin;
    std::string deviceId;
    Callback callback;
    std::vector<Watched> watched;
};
} // namespace vibe::model
