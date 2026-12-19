#pragma once

#include "vibe/commands/AccessLevel.h"

#include <optional>
#include <string_view>

namespace vibe::rpc
{
/**
    Who may talk to the engine's RPC server (pure functions, unit-tested without sockets).

    The server binds to 127.0.0.1 only, so other machines cannot even open a TCP connection. As defence
    in depth every accepted connection is checked again:

    - Remote address: must be loopback (IPv4 127.0.0.0/8, IPv6 ::1, IPv4-mapped ::ffff:127.x.x.x).
    - HTTP Origin header (set by browsers, never by scripts/MCP): absent is allowed (non-browser clients).
      Otherwise only these origins are accepted (T-012, see docs/DECISIONS.md):
        - the desktop app's WebView: https://juce.backend (WebView2, Windows) and juce://juce.backend
          (WKWebView on macOS, WebKitGTK on Linux), the origins of JUCE's WebBrowserComponent resource provider;
        - http://localhost, http://127.0.0.1 or http://[::1] on any port: the Vite dev/preview server and the
          Playwright tests, which serve the UI from a free loopback port;
        - ws://localhost|127.0.0.1|[::1] on any port: some non-browser WebSocket libraries (e.g. IXWebSocket)
          send "ws://host:port" (browsers never do).
      Everything else is rejected, including https/wss localhost origins, *.localhost names and the opaque
      origin "null" (file:// pages, sandboxed iframes), so a web page opened in the user's browser cannot
      drive the engine (cross-site WebSocket hijacking).
    - HTTP Host header: must be 127.0.0.1, localhost or [::1], optionally with a port (defence in depth
      against DNS rebinding; the Origin check already covers browsers).
*/
[[nodiscard]] bool isLoopbackAddress (std::string_view address) noexcept;

/** `origin` is the Origin header value; `hasOrigin` is false when the header was absent. */
[[nodiscard]] bool isAllowedOrigin (bool hasOrigin, std::string_view origin) noexcept;

/** `host` is the Host header value; `hasHost` is false when the header was absent (always rejected). */
[[nodiscard]] bool isAllowedHost (bool hasHost, std::string_view host) noexcept;

/**
    T-024: the access level a client asks for in the query of its WebSocket request URI (the request-target
    of the handshake, e.g. "/?access=read").

    - no query, or an empty one: AccessLevel::full (the default, unchanged for existing clients);
    - exactly one `access=full` or `access=read`: that level;
    - anything else returns nullopt and the connection is refused (close 1008): an unknown value
      (`access=READ`, `access=`), a repeated `access`, or any other query parameter. A misspelt request for
      read access therefore never silently becomes full access.
*/
[[nodiscard]] std::optional<commands::AccessLevel> accessLevelFromRequestUri (std::string_view uri) noexcept;
} // namespace vibe::rpc
