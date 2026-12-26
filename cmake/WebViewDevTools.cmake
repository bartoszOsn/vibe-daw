# Local patches of JUCE's WebView code (T-221, T-157).
#
# The browser's own functions are off in both channels (T-157): the context menu, the shortcuts (reload, print, find, zoom,
# DevTools, back ...) and zooming the page with Ctrl and the wheel or by pinching a touchpad, which no shortcut could undo
# any more. The page still gets all of these keys. WKWebView (macOS) has no such shortcuts and no setting for the menu: it opens empty, which
# shows nothing. WebKitGTK (Linux, development only) is left alone; there the page alone prevents the menu.
#
# WebView2: VIBE_CHANNEL decides about DevTools. Unpatched, JUCE switches them off in
# every build without JUCE_DEBUG and has no call that opens them. Patched, a staging app allows them (F12, Ctrl+Shift+I
# are handled by the page) and has vibeOpenWebViewDevTools(); a production app switches them off, also
# in a debug build, and does not contain that function. Both have vibeWebViewDevToolsSetting(), which asks the WebView.
# Other systems: WKWebView and WebKitGTK have no public call that opens them (ADR T-221-2). A production app on macOS
# does not have them in a debug build either.

# Writes a patched copy of <source> (native/juce_WebBrowserComponent_windows.cpp) for <channel> to <destination>.
function(vibe_write_webview2_patch source channel destination)
  if(channel STREQUAL "staging")
    set(_allowed TRUE)
    set(_open "
// Opens the DevTools window of the app's WebView. 0 if there is none.
extern \"C\" int vibeOpenWebViewDevTools()
{
    return vibeWebView != nullptr && SUCCEEDED (vibeWebView->OpenDevToolsWindow()) ? 1 : 0;
}
")
  else()
    set(_allowed FALSE)
    set(_open "")
  endif()

  file(READ "${source}" _code)
  set(_name juce_WebBrowserComponent_windows.cpp)
  # Single-line matches: a checkout with CRLF line endings patches the same way.
  vibe_replace_exactly_once(${_name} _code "#if ! JUCE_DEBUG" "#if 1 // Vibe DAW patch (T-221)")
  # The app has one WebView; this is called once it exists, and closeWebView() forgets it.
  vibe_replace_exactly_once(${_name} _code "settings->put_AreDevToolsEnabled (false);"
                            "settings->put_AreDevToolsEnabled (${_allowed}); vibeWebView = webView; // Vibe DAW patch (T-221)
            settings->put_AreDefaultContextMenusEnabled (FALSE); // Vibe DAW patch (T-157)
            settings->put_IsZoomControlEnabled (FALSE);
            {
                ComSmartPtr<ICoreWebView2Settings3> settings3;
                settings.QueryInterface (settings3);
                if (settings3 != nullptr)
                    settings3->put_AreBrowserAcceleratorKeysEnabled (FALSE);
                ComSmartPtr<ICoreWebView2Settings5> settings5;
                settings.QueryInterface (settings5);
                if (settings5 != nullptr)
                    settings5->put_IsPinchZoomEnabled (FALSE);
            }")
  vibe_replace_exactly_once(${_name} _code "webViewHandle.environment = nullptr;"
                            "webViewHandle.environment = nullptr; vibeWebView = nullptr; // Vibe DAW patch (T-221)")
  set(_code "// Vibe DAW patch (T-221), see cmake/WebViewDevTools.cmake
#if JUCE_USE_WIN_WEBVIEW2
static ICoreWebView2* vibeWebView = nullptr;
#endif

${_code}
// Vibe DAW patch (T-221), see cmake/WebViewDevTools.cmake
#if JUCE_USE_WIN_WEBVIEW2
// Whether the app's WebView allows DevTools: 1 or 0, -1 if there is no WebView.
extern \"C\" int vibeWebViewDevToolsSetting()
{
    ICoreWebView2Settings* settings = nullptr;
    if (vibeWebView == nullptr || FAILED (vibeWebView->get_Settings (&settings)) || settings == nullptr)
        return -1;
    BOOL enabled = FALSE;
    const auto result = settings->get_AreDevToolsEnabled (&enabled);
    settings->Release();
    return FAILED (result) ? -1 : (enabled ? 1 : 0);
}

// T-157: whether the browser's context menu, shortcuts or zoom (Ctrl and the wheel, pinching) are on in the app's WebView:
// 1 or 0, -1 if there is no WebView or it cannot tell.
extern \"C\" int vibeWebViewBrowserFunctions()
{
    ICoreWebView2Settings* settings = nullptr;
    if (vibeWebView == nullptr || FAILED (vibeWebView->get_Settings (&settings)) || settings == nullptr)
        return -1;
    BOOL menu = TRUE, zoom = TRUE, shortcuts = TRUE, pinchZoom = TRUE;
    ICoreWebView2Settings3* settings3 = nullptr;
    ICoreWebView2Settings5* settings5 = nullptr;
    auto known = SUCCEEDED (settings->get_AreDefaultContextMenusEnabled (&menu))
                 && SUCCEEDED (settings->get_IsZoomControlEnabled (&zoom))
                 && SUCCEEDED (settings->QueryInterface (__uuidof (ICoreWebView2Settings3), (void**) &settings3))
                 && SUCCEEDED (settings->QueryInterface (__uuidof (ICoreWebView2Settings5), (void**) &settings5));
    if (settings3 != nullptr)
    {
        known = SUCCEEDED (settings3->get_AreBrowserAcceleratorKeysEnabled (&shortcuts)) && known;
        settings3->Release();
    }
    if (settings5 != nullptr)
    {
        known = SUCCEEDED (settings5->get_IsPinchZoomEnabled (&pinchZoom)) && known;
        settings5->Release();
    }
    settings->Release();
    return ! known ? -1 : (menu || zoom || shortcuts || pinchZoom ? 1 : 0);
}
${_open}#endif
")
  vibe_write_if_different("${destination}" "${_code}")
endfunction()

# Writes a patched copy of <source> (native/juce_WebBrowserComponent_mac.mm) for <channel> to <destination>.
function(vibe_write_wkwebview_patch source channel destination)
  if(channel STREQUAL "staging")
    set(_allowed true)
  else()
    set(_allowed false)
  endif()
  file(READ "${source}" _code)
  set(_name juce_WebBrowserComponent_mac.mm)
  vibe_replace_exactly_once(${_name} _code "[preferences setValue: @(true) forKey: @\"developerExtrasEnabled\"];"
                            "[preferences setValue: @(${_allowed}) forKey: @\"developerExtrasEnabled\"]; // Vibe DAW patch (T-157)")
  # In the class that JUCE derives from WKWebView. AppKit does not show an empty menu.
  vibe_replace_exactly_once(${_name} _code "if (acceptsFirstMouse)"
                            "this->addMethod (@selector (willOpenMenu:withEvent:), [] (id, SEL, NSMenu* menu, NSEvent*) { [menu removeAllItems]; }); // Vibe DAW patch (T-157)
        if (acceptsFirstMouse)")
  vibe_write_if_different("${destination}" "${_code}")
endfunction()
