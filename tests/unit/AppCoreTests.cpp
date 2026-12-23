// T-012: platform-independent logic of the desktop app (app/core): command line and serving the built UI to the
// WebView. The WebView itself is exercised by the app's --smoke-test in the Windows CI job (T-012 AC2).

#include "support/TestEngine.h"
#include "vibe/app/AppOptions.h"
#include "vibe/app/UiResources.h"
#include "vibe/app/WindowBounds.h"
#include "vibe/rpc/RpcServer.h"

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <string>

using namespace vibe::app;
using vibe::test::TempDir;

namespace
{
AppOptionsParseResult parse (std::initializer_list<const char*> args)
{
    juce::StringArray array;
    for (const auto* arg : args)
        array.add (arg);
    return parseAppOptions (array);
}

std::string asString (const UiResource& resource)
{
    return std::string (reinterpret_cast<const char*> (resource.data.data()), resource.data.size());
}

/** A fake built UI: index.html, assets/app.js, assets/style.css, and a secret file next to the UI folder. */
struct FakeUi
{
    TempDir temp;
    juce::File root = temp.file ("ui");

    FakeUi()
    {
        root.getChildFile ("assets").createDirectory();
        REQUIRE (root.getChildFile ("index.html").replaceWithText ("<!doctype html><title>ui</title>"));
        REQUIRE (root.getChildFile ("assets/app.js").replaceWithText ("console.log(1);"));
        REQUIRE (root.getChildFile ("assets/style.css").replaceWithText ("body{}"));
        REQUIRE (root.getChildFile ("assets/file with space.svg").replaceWithText ("<svg/>"));
        REQUIRE (temp.file ("secret.txt").replaceWithText ("secret"));
        REQUIRE (temp.file ("ui-evil").createDirectory());
        REQUIRE (temp.file ("ui-evil/index.html").replaceWithText ("evil"));
    }
};
} // namespace

TEST_CASE ("T-012 app command line: --smoke-test, --port, --ui-dir, timeout", "[app]")
{
    SECTION ("defaults")
    {
        const auto result = parse ({});
        REQUIRE (result.options.has_value());
        CHECK_FALSE (result.options->smokeTest);
        CHECK (result.options->smokeTestTimeoutSeconds == defaultSmokeTestTimeoutSeconds);
        CHECK (defaultSmokeTestTimeoutSeconds == 60);
        CHECK_FALSE (result.options->port.has_value());
        CHECK_FALSE (result.options->uiDirectory.has_value());
    }

    SECTION ("all options")
    {
        const auto uiDir = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("ui");
        const auto result = parse ({"--smoke-test", "--smoke-test-timeout", "120", "--port", "0", "--ui-dir",
                                    uiDir.getFullPathName().toRawUTF8()});
        REQUIRE (result.options.has_value());
        CHECK (result.options->smokeTest);
        CHECK (result.options->smokeTestTimeoutSeconds == 120);
        CHECK (result.options->port == 0);
        CHECK (result.options->uiDirectory == uiDir);
        CHECK (result.ignored.empty());
    }

    SECTION ("invalid values are errors")
    {
        for (const auto& args : {std::vector<const char*>{"--port"},
                                 {"--port", "65536"},
                                 {"--port", "-1"},
                                 {"--port", "12x"},
                                 {"--smoke-test-timeout", "0"},
                                 {"--smoke-test-timeout"},
                                 {"--ui-dir", "relative/ui"},
                                 {"--ui-dir"}})
        {
            juce::StringArray array;
            for (const auto* arg : args)
                array.add (arg);
            const auto result = parseAppOptions (array);
            INFO (array.joinIntoString (" "));
            CHECK_FALSE (result.options.has_value());
            CHECK_FALSE (result.error.empty());
        }
    }

    SECTION ("unknown arguments (e.g. macOS -psn_...) are ignored, not fatal")
    {
        const auto result = parse ({"-psn_0_12345", "--smoke-test"});
        REQUIRE (result.options.has_value());
        CHECK (result.options->smokeTest);
        CHECK (result.ignored == std::vector<std::string>{"-psn_0_12345"});
    }

    SECTION ("usage mentions every option and the default port")
    {
        const auto usage = appUsage();
        for (const auto* option : {"--port", "--ui-dir", "--smoke-test", "--smoke-test-timeout", "--version"})
            CHECK (usage.find (option) != std::string::npos);
        CHECK (usage.find (std::to_string (vibe::rpc::defaultRpcPort)) != std::string::npos);
    }
}

TEST_CASE ("T-044 AC2 app command line: --smoke-test=plugin-editor needs --smoke-test-plugin", "[app]")
{
    const auto plugin = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("VibeTestGain.vst3");
    const auto result =
        parse ({"--smoke-test=plugin-editor", "--smoke-test-plugin", plugin.getFullPathName().toRawUTF8()});
    REQUIRE (result.options.has_value());
    CHECK (result.options->smokeTest);
    CHECK (result.options->smokeTestKind == SmokeTestKind::pluginEditor);
    CHECK (result.options->smokeTestPlugin == plugin);

    for (const auto& args : {std::vector<const char*>{"--smoke-test=plugin-editor"},
                             {"--smoke-test=plugin-editor", "--smoke-test-plugin"},
                             {"--smoke-test=plugin-editor", "--smoke-test-plugin", "relative/Gain.vst3"}})
    {
        juce::StringArray array;
        for (const auto* arg : args)
            array.add (arg);
        const auto invalid = parseAppOptions (array);
        INFO (array.joinIntoString (" "));
        CHECK_FALSE (invalid.options.has_value());
        CHECK_FALSE (invalid.error.empty());
    }

    const auto usage = appUsage();
    CHECK (usage.find ("--smoke-test=plugin-editor") != std::string::npos);
    CHECK (usage.find ("--smoke-test-plugin") != std::string::npos);
}

TEST_CASE ("T-012 app serves the built UI to the WebView by request path", "[app]")
{
    const FakeUi ui;

    SECTION ("root and index.html")
    {
        for (const auto* path : {"/", "", "/index.html", "/?engine=ws%3A%2F%2F127.0.0.1%3A7653", "/index.html#x"})
        {
            INFO (path);
            const auto resource = loadUiResource (ui.root, path);
            REQUIRE (resource.has_value());
            CHECK (asString (*resource) == "<!doctype html><title>ui</title>");
            CHECK (resource->mimeType == "text/html; charset=utf-8");
        }
    }

    SECTION ("assets with MIME types (module scripts need a JavaScript MIME type)")
    {
        const auto js = loadUiResource (ui.root, "/assets/app.js");
        REQUIRE (js.has_value());
        CHECK (asString (*js) == "console.log(1);");
        CHECK (js->mimeType == "text/javascript; charset=utf-8");

        const auto css = loadUiResource (ui.root, "/assets/style.css?v=2");
        REQUIRE (css.has_value());
        CHECK (css->mimeType == "text/css; charset=utf-8");

        const auto svg = loadUiResource (ui.root, "/assets/file%20with%20space.svg");
        REQUIRE (svg.has_value());
        CHECK (svg->mimeType == "image/svg+xml");

        // getChildFile, not juce::File ("/x/..."): a rooted path without a drive is not absolute on Windows and
        // trips a JUCE assertion there.
        CHECK (uiMimeTypeFor (ui.temp.file ("a.WOFF2")) == "font/woff2");
        CHECK (uiMimeTypeFor (ui.temp.file ("a.unknown")) == "application/octet-stream");
    }

    SECTION ("nothing outside the UI folder, no directories, no missing files")
    {
        for (const auto* path :
             {"/../secret.txt", "/assets/../../secret.txt", "/%2e%2e/secret.txt", "/assets/%2E%2E/%2E%2E/secret.txt",
              "/..\\secret.txt", "/assets\\app.js", "//etc/passwd", "/C:/Windows/win.ini", "/assets", "/assets/",
              "/missing.js", "/./index.html", "/../ui-evil/index.html", "/assets/app.js%00.png"})
        {
            INFO (path);
            CHECK_FALSE (resolveUiResourcePath (ui.root, path).has_value());
            CHECK_FALSE (loadUiResource (ui.root, path).has_value());
        }
    }

    SECTION ("no UI folder")
    {
        CHECK_FALSE (loadUiResource (juce::File(), "/").has_value());
        CHECK_FALSE (loadUiResource (ui.temp.file ("nope"), "/").has_value());
        CHECK (isUiDirectory (ui.root));
        CHECK_FALSE (isUiDirectory (ui.temp.file ("nope")));
    }
}

TEST_CASE ("T-012 app locates the bundled UI and builds the start URL with the engine port", "[app]")
{
#if JUCE_MAC
    const juce::File executable ("/Applications/Vibe DAW.app/Contents/MacOS/Vibe DAW");
    CHECK (bundledUiDirectory (executable) == juce::File ("/Applications/Vibe DAW.app/Contents/Resources/ui"));
#elif JUCE_WINDOWS
    const juce::File executable ("C:\\Program Files\\Vibe DAW\\Vibe DAW.exe");
    CHECK (bundledUiDirectory (executable) == juce::File ("C:\\Program Files\\Vibe DAW\\ui"));
#else
    const juce::File executable ("/opt/vibe-daw/Vibe DAW");
    CHECK (bundledUiDirectory (executable) == juce::File ("/opt/vibe-daw/ui"));
#endif

    CHECK (uiStartUrl ("https://juce.backend/", 51234) ==
           "https://juce.backend/index.html?engine=ws%3A%2F%2F127.0.0.1%3A51234");
    CHECK (uiStartUrl ("juce://juce.backend/", 7653) ==
           "juce://juce.backend/index.html?engine=ws%3A%2F%2F127.0.0.1%3A7653");
}

namespace
{
enum class TaskbarEdge
{
    bottom,
    top,
    left
};

/** Logical work area (juce::Displays userArea) of a display at `origin`: the physical size divided by the
    scale, minus a taskbar of 48 physical pixels (Windows default) on one edge. */
WindowRect logicalWorkArea (int physicalWidth, int physicalHeight, double scale, TaskbarEdge edge = TaskbarEdge::bottom,
                            int originX = 0, int originY = 0)
{
    const auto width = static_cast<int> (std::floor (physicalWidth / scale));
    const auto height = static_cast<int> (std::floor (physicalHeight / scale));
    const auto taskbar = static_cast<int> (std::ceil (48 / scale));
    switch (edge)
    {
    case TaskbarEdge::top:
        return {originX, originY + taskbar, width, height - taskbar};
    case TaskbarEdge::left:
        return {originX + taskbar, originY, width - taskbar, height};
    case TaskbarEdge::bottom:
        break;
    }
    return {originX, originY, width, height - taskbar};
}
} // namespace

TEST_CASE ("T-093 AC1 initial window bounds lie inside the work area with the title bar visible", "[app]")
{
    struct Display
    {
        int width;
        int height;
    };
    const Display displays[] = {{1280, 720}, {1366, 768}, {1920, 1080}, {3840, 2160}};
    const double scales[] = {1.0, 1.25, 1.5, 2.0};
    // The estimate used before the window exists, a typical real Windows 11 frame, and no frame (macOS/Linux
    // window managers that report none).
    const WindowFrame frames[] = {estimatedNativeFrame, WindowFrame{31, 8, 8, 8}, WindowFrame{}};
    const TaskbarEdge edges[] = {TaskbarEdge::bottom, TaskbarEdge::top, TaskbarEdge::left};

    for (const auto& display : displays)
        for (const auto scale : scales)
            for (const auto& frame : frames)
                for (const auto edge : edges)
                    for (const auto originX : {0, -1920})
                    {
                        const auto workArea = logicalWorkArea (display.width, display.height, scale, edge, originX);
                        const auto bounds = computeInitialWindowBounds (workArea, preferredWindowSize,
                                                                        minimumWindowSize, frame, defaultWindowMargin);
                        INFO ("display " << display.width << "x" << display.height << " @" << scale << " work area "
                                         << describe (workArea) << " frame top " << frame.top << " -> client "
                                         << describe (bounds.client) << " outer " << describe (bounds.outer));

                        // Fully inside: the whole window including its native frame.
                        CHECK (workArea.contains (bounds.outer));
                        CHECK (bounds.outer == frame.expand (bounds.client));
                        // Title bar visible: the top edge of the frame is on screen, below the work area's top.
                        CHECK (bounds.outer.y >= workArea.y);
                        CHECK (bounds.client.y - frame.top >= workArea.y);
                        CHECK (bounds.outer.x >= workArea.x);
                        // Centred (within one pixel of rounding).
                        CHECK (std::abs ((bounds.outer.x - workArea.x) - (workArea.right() - bounds.outer.right())) <=
                               1);
                        CHECK (std::abs ((bounds.outer.y - workArea.y) - (workArea.bottom() - bounds.outer.bottom())) <=
                               1);
                        // Never larger than preferred; the minimum (resize limit) never exceeds the window.
                        CHECK (bounds.client.width >= 1);
                        CHECK (bounds.client.height >= 1);
                        CHECK (bounds.client.width <= preferredWindowSize.width);
                        CHECK (bounds.client.height <= preferredWindowSize.height);
                        CHECK (bounds.minimumClient.width <= bounds.client.width);
                        CHECK (bounds.minimumClient.height <= bounds.client.height);
                    }
}

TEST_CASE ("T-093 AC1 preferred size when it fits, shrunk to the work area otherwise", "[app]")
{
    SECTION ("1920x1080 at 100 %: preferred 1280x800, centred with the frame")
    {
        const WindowRect workArea{0, 0, 1920, 1032};
        const auto bounds = computeInitialWindowBounds (workArea, {1280, 800}, {800, 500}, {31, 8, 8, 8}, 16);
        CHECK (bounds.client == WindowRect{320, 127, 1280, 800});
        CHECK (bounds.outer == WindowRect{312, 96, 1296, 839});
        CHECK (bounds.minimumClient == WindowSize{800, 500});
    }

    SECTION ("1920x1080 at 150 % (the PM's case): height shrinks to fit, margin kept")
    {
        const WindowRect workArea{0, 0, 1280, 688};
        const auto bounds = computeInitialWindowBounds (workArea, {1280, 800}, {800, 500}, {31, 8, 8, 8}, 16);
        CHECK (bounds.outer == WindowRect{16, 16, 1248, 656});
        CHECK (bounds.client == WindowRect{24, 47, 1232, 617});
        CHECK (bounds.minimumClient == WindowSize{800, 500});
    }

    SECTION ("tiny work area: margin and minimum shrink, still inside")
    {
        const WindowRect workArea{100, 50, 600, 400};
        const auto bounds = computeInitialWindowBounds (workArea, {1280, 800}, {800, 500}, {40, 8, 8, 8}, 16);
        CHECK (bounds.outer == WindowRect{100, 50, 600, 400});
        CHECK (bounds.client == WindowRect{108, 90, 584, 352});
        CHECK (bounds.minimumClient == WindowSize{584, 352});
    }

    SECTION ("work area on a secondary display at negative coordinates")
    {
        const WindowRect workArea{-2560, -200, 2560, 1400};
        const auto bounds = computeInitialWindowBounds (workArea, {1280, 800}, {800, 500}, {}, 16);
        CHECK (bounds.client == WindowRect{-1920, 100, 1280, 800});
        CHECK (workArea.contains (bounds.outer));
    }
}

TEST_CASE ("T-093 AC2 window placement check and log format", "[app]")
{
    const WindowRect workArea{0, 0, 1024, 728};
    CHECK (workArea.contains ({0, 0, 1024, 728}));
    CHECK (workArea.contains ({10, 10, 100, 100}));
    CHECK_FALSE (workArea.contains ({-1, 10, 100, 100}));
    CHECK_FALSE (workArea.contains ({10, -31, 100, 100}));
    CHECK_FALSE (workArea.contains ({0, 0, 1025, 728}));
    CHECK_FALSE (workArea.contains ({0, 0, 1024, 729}));
    CHECK (describe ({-8, 12, 1296, 839}) == "-8,12,1296,839");
}
