# T-157 AC2: JUCE's WebView code as it is compiled for the app on Windows and macOS (cmake/WebViewDevTools.cmake). In both
# channels the browser's menu, shortcuts and zoom are off; DevTools are on in no production app.
function(expect file text wanted)
  file(READ "${PATCHED_DIR}/${file}" _code)
  string(FIND "${_code}" "${text}" _at)
  if(wanted AND _at EQUAL -1)
    message(SEND_ERROR "${file}: '${text}' is missing")
  elseif(NOT wanted AND NOT _at EQUAL -1)
    message(SEND_ERROR "${file}: contains '${text}'")
  endif()
endfunction()

foreach(_channel staging production)
  set(_windows "${_channel}/juce_WebBrowserComponent_windows.cpp")
  foreach(_setting put_AreDefaultContextMenusEnabled put_AreBrowserAcceleratorKeysEnabled put_IsZoomControlEnabled
                   put_IsPinchZoomEnabled)
    expect(${_windows} "${_setting} (FALSE)" TRUE)
    expect(${_windows} "${_setting} (TRUE)" FALSE)
  endforeach()
  expect("${_channel}/juce_WebBrowserComponent_mac.mm"
         "this->addMethod (@selector (willOpenMenu:withEvent:), [] (id, SEL, NSMenu* menu, NSEvent*) { [menu removeAllItems]; });"
         TRUE)
endforeach()
expect(production/juce_WebBrowserComponent_windows.cpp "put_AreDevToolsEnabled (FALSE)" TRUE)
expect(production/juce_WebBrowserComponent_mac.mm "@(true) forKey: @\"developerExtrasEnabled\"" FALSE)
expect(production/juce_WebBrowserComponent_mac.mm "@(false) forKey: @\"developerExtrasEnabled\"" TRUE)
