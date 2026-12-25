# Desktop app (docs/ARCHITECTURE.md §1): JUCE window + WebView hosting ui/, engine in-process.
#
# vibe_app_core: platform-independent shell logic (command line, serving the built UI to the WebView, initial
# window bounds, the audio-output smoke check, plugin editor windows (T-044)). Built on every platform and
# unit-tested by vibe-tests (tests/unit/AppCoreTests.cpp), also where the app is not built.
add_library(vibe_app_core STATIC core/AppChannel.cpp core/AppOptions.cpp core/AudioOutputCheck.cpp
                                 core/DevToolsCheck.cpp core/EngineLogForwarder.cpp core/McpInfoCheck.cpp
                                 core/NativeBridge.cpp core/PluginEditorWindows.cpp core/UiResources.cpp
                                 core/WebViewJson.cpp core/WindowBounds.cpp)
# T-221: only these files depend on the channel (and JUCE's WebView2 code, cmake/WebViewDevTools.cmake), so a build of the
# other channel compiles little.
string(COMPARE EQUAL "${VIBE_CHANNEL}" "staging" _vibe_is_staging)
set_source_files_properties(core/AppChannel.cpp src/DevTools.cpp
                            PROPERTIES COMPILE_DEFINITIONS "VIBE_CHANNEL_STAGING=${_vibe_is_staging}")
add_library(vibe::app_core ALIAS vibe_app_core)
target_include_directories(vibe_app_core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")

# T-035: the script that defines window.vibeNative in the WebView, embedded as a raw string literal. The UI's
# Playwright tests load the same file (ui/e2e/nativeBridge.spec.ts).
set(_vibe_bridge_js "${CMAKE_CURRENT_SOURCE_DIR}/bridge/vibeNativeBridge.js")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_vibe_bridge_js}")
file(READ "${_vibe_bridge_js}" VIBE_NATIVE_BRIDGE_JS)
string(LENGTH "${VIBE_NATIVE_BRIDGE_JS}" _vibe_bridge_js_length)
if(_vibe_bridge_js_length GREATER 16000)
  # MSVC limits a single string literal to about 16 KB.
  message(FATAL_ERROR "app/bridge/vibeNativeBridge.js is too large to embed as one string literal")
endif()
# T-096: printable ASCII, tab and newlines only. JUCE's Linux WebView backend hands user scripts to its WebKit
# helper process as JSON and rebuilds a juce::String from the raw bytes, which asserts on non-ASCII bytes.
string(REGEX MATCH "[^\t\n\r -~]" _vibe_bridge_js_non_ascii "${VIBE_NATIVE_BRIDGE_JS}")
if(NOT _vibe_bridge_js_non_ascii STREQUAL "")
  message(FATAL_ERROR "app/bridge/vibeNativeBridge.js must contain only ASCII characters (write \\uXXXX escapes)")
endif()
configure_file(bridge/NativeBridgeScript.h.in "${CMAKE_CURRENT_BINARY_DIR}/generated/vibe/app/NativeBridgeScript.h"
               @ONLY)
target_include_directories(vibe_app_core PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_link_libraries(vibe_app_core PUBLIC vibe::engine PRIVATE juce::juce_recommended_warning_flags)
set_target_properties(vibe_app_core PROPERTIES POSITION_INDEPENDENT_CODE ON)

if(NOT VIBE_BUILD_APP)
  return()
endif()

# App icon, chosen by the PM: a "V" of waveform bars on orange. icon.svg is the source drawing; the PNGs are 1024 px
# renders of it. JUCE generates the .ico / .icns from them. The macOS render has the transparent margin macOS icons use.
if(APPLE)
  set(_vibe_app_icon "${CMAKE_CURRENT_SOURCE_DIR}/icon/icon-macos.png")
else()
  set(_vibe_app_icon "${CMAKE_CURRENT_SOURCE_DIR}/icon/icon-windows.png")
endif()

# The app executable: "Vibe DAW.exe" (Windows), "Vibe DAW.app" (macOS), "Vibe DAW" (Linux) in
# <build>/app/VibeDAW_artefacts/<config>/.
juce_add_gui_app(
  VibeDAW
  PRODUCT_NAME "Vibe DAW"
  VERSION "${PROJECT_VERSION}"
  COMPANY_NAME "Vibe DAW"
  BUNDLE_ID "dev.vibedaw.VibeDAW"
  ICON_BIG "${_vibe_app_icon}"
  NEEDS_WEB_BROWSER TRUE)
target_sources(VibeDAW PRIVATE src/Main.cpp src/DevTools.cpp)
# JUCE modules (incl. juce_gui_extra with JUCE_WEB_BROWSER=1) are compiled into vibe::engine; do not link
# juce:: module targets here, or they would be compiled a second time.
target_link_libraries(VibeDAW PRIVATE vibe::app_core vibe::engine juce::juce_recommended_warning_flags)

# The built UI (ui/dist, `pnpm --filter ui build`) is copied into the app: next to the executable in ui/
# (Windows, Linux) or into Contents/Resources/ui (macOS). Runs on every build so a rebuilt UI is always picked
# up; a missing UI is only a warning (the app then shows a page explaining how to build it).
#
# T-100: the same target copies the self-contained MCP server bundle (mcp-server/dist/main.js, `pnpm --filter
# @vibe-daw/mcp-server build`) to where app.getMcpInfo looks for it: <exe dir>/mcp-server/dist/main.js (Windows,
# Linux) or Contents/Resources/mcp-server/dist/main.js (macOS). A missing bundle is only a warning.
set(VIBE_UI_DIST_DIR "${PROJECT_SOURCE_DIR}/ui/dist" CACHE PATH "Built UI copied into the desktop app")
set(VIBE_MCP_SERVER_DIST_DIR "${PROJECT_SOURCE_DIR}/mcp-server/dist"
    CACHE PATH "Built MCP server bundle (main.js) copied into the desktop app")
if(APPLE)
  set(_vibe_ui_destination "$<TARGET_BUNDLE_CONTENT_DIR:VibeDAW>/Resources/ui")
  set(_vibe_mcp_destination "$<TARGET_BUNDLE_CONTENT_DIR:VibeDAW>/Resources/mcp-server/dist")
else()
  set(_vibe_ui_destination "$<TARGET_FILE_DIR:VibeDAW>/ui")
  set(_vibe_mcp_destination "$<TARGET_FILE_DIR:VibeDAW>/mcp-server/dist")
endif()
set(_vibe_license_args)
if(WIN32 AND VIBE_WEBVIEW2_LICENSE_FILE)
  # BSD-3-Clause requires the notice to travel with the binary (WebView2LoaderStatic.lib is linked in).
  set(_vibe_license_args -DLICENSE_SOURCE=${VIBE_WEBVIEW2_LICENSE_FILE}
                         -DLICENSE_DESTINATION=$<TARGET_FILE_DIR:VibeDAW>/licenses/WebView2-SDK-LICENSE.txt)
endif()
add_custom_target(
  VibeDAW_ui ALL
  COMMAND "${CMAKE_COMMAND}" "-DSOURCE=${VIBE_UI_DIST_DIR}" "-DDESTINATION=${_vibe_ui_destination}"
          ${_vibe_license_args} -P "${CMAKE_CURRENT_SOURCE_DIR}/CopyUi.cmake"
  COMMAND "${CMAKE_COMMAND}" "-DSOURCE=${VIBE_MCP_SERVER_DIST_DIR}" "-DDESTINATION=${_vibe_mcp_destination}" -P
          "${CMAKE_CURRENT_SOURCE_DIR}/CopyMcpServer.cmake"
  COMMENT "Copying the built UI and MCP server into the desktop app"
  VERBATIM)
add_dependencies(VibeDAW_ui VibeDAW)

# T-092: libmp3lame (LGPL, a separate shared library the engine links dynamically) and its licence files go with the
# app, so the app folder / bundle runs on its own and can be shipped as is (docs/THIRD_PARTY.md):
#   Windows, Linux: libmp3lame next to the executable, licences in licenses/ (Linux: RPATH $ORIGIN)
#   macOS:          Contents/Frameworks/libmp3lame.0.dylib (RPATH @executable_path/../Frameworks),
#                   licences in Contents/Resources/licenses/
if(APPLE)
  set_property(TARGET VibeDAW APPEND PROPERTY BUILD_RPATH "@executable_path/../Frameworks")
  vibe_copy_lame_runtime(VibeDAW "$<TARGET_BUNDLE_CONTENT_DIR:VibeDAW>/Resources")
  add_custom_command(
    TARGET VibeDAW
    POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E make_directory "$<TARGET_BUNDLE_CONTENT_DIR:VibeDAW>/Frameworks"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:vibe_mp3lame>"
            "$<TARGET_BUNDLE_CONTENT_DIR:VibeDAW>/Frameworks/$<TARGET_SONAME_FILE_NAME:vibe_mp3lame>"
    COMMENT "Copying libmp3lame into the app bundle"
    VERBATIM)
else()
  if(NOT WIN32)
    set_property(TARGET VibeDAW APPEND PROPERTY BUILD_RPATH "$ORIGIN")
  endif()
  vibe_copy_lame_runtime(VibeDAW "$<TARGET_FILE_DIR:VibeDAW>" WITH_LIBRARY)
endif()

# T-117: the Windows build includes JUCE's ASIO device type, compiled against the Steinberg ASIO SDK headers in
# third_party/asiosdk (GPLv3 option of the dual-licensed SDK). Its licence, the GPLv3 text and a notice naming the
# SDK version, URL, hash and files go into licenses/ next to the app (docs/THIRD_PARTY.md).
if(WIN32)
  set(_vibe_asio_sdk_dir "${PROJECT_SOURCE_DIR}/third_party/asiosdk")
  add_custom_command(
    TARGET VibeDAW
    POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E make_directory "$<TARGET_FILE_DIR:VibeDAW>/licenses"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${_vibe_asio_sdk_dir}/LICENSE.txt"
            "$<TARGET_FILE_DIR:VibeDAW>/licenses/ASIO-SDK-LICENSE.txt"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${PROJECT_SOURCE_DIR}/LICENSE"
            "$<TARGET_FILE_DIR:VibeDAW>/licenses/ASIO-SDK-GPL-3.0.txt"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${_vibe_asio_sdk_dir}/ASIO-SDK-SOURCE.txt"
            "$<TARGET_FILE_DIR:VibeDAW>/licenses/ASIO-SDK-SOURCE.txt"
    COMMENT "Copying the ASIO SDK licence files to the app"
    VERBATIM)
  unset(_vibe_asio_sdk_dir)
endif()

# T-132: Rubber Band (GPL-2.0-or-later, used under GPLv3) is linked statically into the engine on every platform. The
# GPLv3 text and a notice naming the exact source go with the app (docs/THIRD_PARTY.md).
if(APPLE)
  set(_vibe_licence_dir "$<TARGET_BUNDLE_CONTENT_DIR:VibeDAW>/Resources/licenses")
else()
  set(_vibe_licence_dir "$<TARGET_FILE_DIR:VibeDAW>/licenses")
endif()
add_custom_command(
  TARGET VibeDAW
  POST_BUILD
  COMMAND "${CMAKE_COMMAND}" -E make_directory "${_vibe_licence_dir}"
  COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${PROJECT_SOURCE_DIR}/LICENSE"
          "${_vibe_licence_dir}/RUBBERBAND-GPL-3.0.txt"
  COMMAND "${CMAKE_COMMAND}" -E copy_if_different
          "${PROJECT_SOURCE_DIR}/third_party/rubberband/RUBBERBAND-SOURCE.txt"
          "${_vibe_licence_dir}/RUBBERBAND-SOURCE.txt"
  COMMENT "Copying the Rubber Band licence files to the app"
  VERBATIM)
unset(_vibe_licence_dir)
