#pragma once

#include <string_view>

namespace vibe::rpc
{
/**
    Who may talk to the engine's RPC server (pure functions, unit-tested without sockets).

    The server binds to 127.0.0.1 only, so other machines cannot even open a TCP connection. As defence
    in depth every accepted connection is checked again:

    - Remote address: must be loopback (IPv4 127.0.0.0/8, IPv6 ::1, IPv4-mapped ::ffff:127.x.x.x).
    - HTTP Origin header (set by browsers, never by scripts/MCP): absent is allowed (non-browser clients);
      otherwise the scheme must be http, https, ws or wss (some WebSocket client libraries, e.g.
      IXWebSocket, send "ws://host:port"; browsers never do) and the host must be localhost, a
      *.localhost name, 127.0.0.1 or [::1] (any port). Everything else, including the opaque origin "null" (file://
   pages, sandboxed iframes), is rejected, so a web page opened in the user's browser cannot drive the engine
      (cross-site WebSocket hijacking).
      TODO(T-011): restrict browser origins to the app's own origin(s) (WebView / dev server) once they are
      fixed; until then any localhost origin on any port is accepted.
    - HTTP Host header: must be 127.0.0.1, localhost or [::1], optionally with a port (defence in depth
      against DNS rebinding; the Origin check already covers browsers).
*/
[[nodiscard]] bool isLoopbackAddress (std::string_view address) noexcept;

/** `origin` is the Origin header value; `hasOrigin` is false when the header was absent. */
[[nodiscard]] bool isAllowedOrigin (bool hasOrigin, std::string_view origin) noexcept;

/** `host` is the Host header value; `hasHost` is false when the header was absent (always rejected). */
[[nodiscard]] bool isAllowedHost (bool hasHost, std::string_view host) noexcept;
} // namespace vibe::rpc
