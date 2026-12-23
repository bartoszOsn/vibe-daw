#include "vibe/app/PluginEditorWindows.h"

#include <algorithm>

namespace vibe::app
{
namespace
{
/** The plugin's editor (or a generic one), keeping the window content the editor's size. */
class EditorContent final : public juce::Component
{
public:
    explicit EditorContent (juce::AudioPluginInstance& instance)
    {
        // The caller owns the editor; it must be deleted before the plugin instance (the window is closed by
        // Tracktion before the plugin is deinitialised).
        editor.reset (instance.createEditorIfNeeded());
        if (editor == nullptr)
            editor = std::make_unique<juce::GenericAudioProcessorEditor> (instance);
        addAndMakeVisible (*editor);
        fitToEditor();
    }

    [[nodiscard]] juce::AudioProcessorEditor& pluginEditor() noexcept { return *editor; }

    void resized() override { editor->setBounds (getLocalBounds()); }

    void childBoundsChanged (juce::Component* child) override
    {
        if (child == editor.get())
            fitToEditor();
    }

private:
    void fitToEditor() { setSize (std::max (8, editor->getWidth()), std::max (8, editor->getHeight())); }

    std::unique_ptr<juce::AudioProcessorEditor> editor;
};

class PluginEditorWindow final : public juce::DocumentWindow
{
public:
    PluginEditorWindow (tracktion::Plugin& pluginToShow, juce::AudioPluginInstance& instance,
                        const model::PluginEditorHost& host)
        : juce::DocumentWindow (model::editorWindowTitle (pluginToShow), juce::Colours::black,
                                juce::DocumentWindow::closeButton | juce::DocumentWindow::minimiseButton)
        , plugin (pluginToShow)
        , watcher (pluginToShow,
                   [&host] (const model::ParameterGesture& gesture) { host.reportParameterGesture (gesture); })
    {
        setUsingNativeTitleBar (true);
        content = std::make_unique<EditorContent> (instance);
        setContentNonOwned (content.get(), true);

        auto& editor = content->pluginEditor();
        setResizable (editor.isResizable(), false);
        if (editor.isResizable())
            if (const auto* limits = editor.getConstrainer())
            {
                // Editors often leave the minimum at 0, which JUCE's window limits do not accept.
                const auto minWidth = std::max (1, limits->getMinimumWidth());
                const auto minHeight = std::max (1, limits->getMinimumHeight());
                setResizeLimits (minWidth, minHeight, std::max (minWidth, limits->getMaximumWidth()),
                                 std::max (minHeight, limits->getMaximumHeight()));
            }

        // Where the window was last (this session), else offset from the focused window; kept on screen.
        setTopLeftPosition (plugin.windowState->choosePositionForPluginWindow());
        if (const auto* display = juce::Desktop::getInstance().getDisplays().getDisplayForRect (getBounds()))
            setBounds (getBounds().constrainedWithin (display->userArea));
        trackPosition = true;
        setVisible (true);
        toFront (true);
    }

    ~PluginEditorWindow() override
    {
        trackPosition = false;
        clearContentComponent();
        content.reset();
    }

    void closeButtonPressed() override
    {
        // Tracktion deletes this window; do it after the button's click handler has returned.
        juce::MessageManager::callAsync (
            [self = juce::Component::SafePointer<PluginEditorWindow> (this)]
            {
                if (self != nullptr) // the window exists, so its plugin does too
                    self->plugin.windowState->closeWindowExplicitly();
            });
    }

    void moved() override
    {
        juce::DocumentWindow::moved();
        if (trackPosition)
            plugin.windowState->lastWindowBounds = getBounds();
    }

private:
    tracktion::Plugin& plugin;
    model::ParameterGestureWatcher watcher;
    std::unique_ptr<EditorContent> content;
    bool trackPosition = false;
};
} // namespace

std::unique_ptr<juce::Component> PluginEditorWindows::createPluginWindow (tracktion::PluginWindowState& state)
{
    auto* windowState = dynamic_cast<tracktion::Plugin::WindowState*> (&state);
    if (windowState == nullptr || model::editorUnavailableReason (windowState->plugin).has_value())
        return nullptr;
    auto* external = dynamic_cast<tracktion::ExternalPlugin*> (&windowState->plugin);
    auto* instance = external != nullptr ? external->getAudioPluginInstance() : nullptr;
    if (instance == nullptr)
        return nullptr;
    return std::make_unique<PluginEditorWindow> (windowState->plugin, *instance, *this);
}
} // namespace vibe::app
