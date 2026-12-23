#pragma once

#include "vibe/model/PluginEditors.h"

#include <memory>

namespace vibe::app
{
/**
    The desktop app's plugin editor windows (T-044, vibe/model/PluginEditors.h): a native top-level window per VST3
    device hosting the plugin's editor (or JUCE's generic editor if the plugin has none). Title "<track> - <device>";
    size from the editor, which resizes the window when it changes size; resizable only if the editor is. Closing
    the window with its close button closes it like device.closeEditor. The window watches the plugin's parameter
    gestures and passes them to the host's gesture handler (one undo step per gesture). Tracktion owns the windows
    and closes them when the device goes away (see PluginEditors.h). Message thread only.
*/
class PluginEditorWindows final : public model::PluginEditorHost
{
public:
    std::unique_ptr<juce::Component> createPluginWindow (tracktion::PluginWindowState& state) override;
};
} // namespace vibe::app
