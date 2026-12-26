/**
 * Switches the browser's own context menu off everywhere (T-157): a right-click shows one of our menus or nothing. In
 * the desktop app the WebView's setting does the same (cmake/WebViewDevTools.cmake); macOS and a browser have no setting.
 * On window and in the capture phase, so no handler can keep the event from it.
 */
export function disableBrowserMenu(): void {
  window.addEventListener("contextmenu", (event) => event.preventDefault(), true);
}
