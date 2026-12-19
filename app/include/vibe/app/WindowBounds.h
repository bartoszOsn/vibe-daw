#pragma once

#include <string>

namespace vibe::app
{
/** A rectangle in logical (DPI-scaled) desktop pixels, like juce::Rectangle<int> from juce::Displays. */
struct WindowRect
{
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;

    [[nodiscard]] int right() const { return x + width; }
    [[nodiscard]] int bottom() const { return y + height; }
    /** True if `other` lies fully inside this rectangle (edges may touch). */
    [[nodiscard]] bool contains (const WindowRect& other) const;

    bool operator== (const WindowRect&) const = default;
};

struct WindowSize
{
    int width = 0;
    int height = 0;

    bool operator== (const WindowSize&) const = default;
};

/** Native window frame around the client area (title bar on top, resize borders), in logical pixels. */
struct WindowFrame
{
    int top = 0;
    int left = 0;
    int bottom = 0;
    int right = 0;

    /** The outer window rectangle (frame included) of a client rectangle. */
    [[nodiscard]] WindowRect expand (const WindowRect& client) const;

    bool operator== (const WindowFrame&) const = default;
};

/** Size of the client area (the UI) on first launch when it fits on the screen. */
inline constexpr WindowSize preferredWindowSize{1280, 800};
/** Smallest client area the user can resize to, unless the screen is smaller. */
inline constexpr WindowSize minimumWindowSize{800, 500};
/** Free space kept between the window (frame included) and the edges of the work area, if there is room. */
inline constexpr int defaultWindowMargin = 16;
/** Frame assumed before the native window exists (Windows 10/11 title bar ~31 px plus invisible 7-8 px resize
    borders); replaced by the real frame once the window is on screen. Generous on purpose. */
inline constexpr WindowFrame estimatedNativeFrame{40, 8, 8, 8};

struct InitialWindowBounds
{
    /** Client area (what juce::DocumentWindow::setBounds takes with a native title bar). */
    WindowRect client;
    /** Client area plus the native frame; lies inside the work area. */
    WindowRect outer;
    /** Minimum client size for setResizeLimits: minimumWindowSize, shrunk if the work area is smaller. */
    WindowSize minimumClient;
};

/**
    Bounds of the main window on first launch (T-093). `workArea` is the display's user area in logical pixels
    (juce::Displays::Display::userArea: DPI-scaled, without the taskbar/menu bar). The window is centred and
    its outer rectangle (client + `frame`) lies inside the work area, keeping `margin` free on each side when
    there is room; the client gets `preferred` if that fits, otherwise everything that is available. The
    minimum client size never exceeds what fits. Sizes are at least 1x1. Pure function, no JUCE window needed.
*/
[[nodiscard]] InitialWindowBounds computeInitialWindowBounds (const WindowRect& workArea,
                                                              WindowSize preferred = preferredWindowSize,
                                                              WindowSize minimum = minimumWindowSize,
                                                              WindowFrame frame = estimatedNativeFrame,
                                                              int margin = defaultWindowMargin);

/** "x,y,w,h", for log lines. */
[[nodiscard]] std::string describe (const WindowRect& rect);
} // namespace vibe::app
