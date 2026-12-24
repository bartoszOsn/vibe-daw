#pragma once

// Private to engine/rpc: the WebSocket transport of RpcServer. This header and WebSocketTransport.cpp are
// the only places that use IXWebSocket; they include no JUCE headers (keeps winsock/JUCE apart on Windows).

#include "vibe/commands/AccessLevel.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace vibe::rpc
{
using ClientId = std::uint64_t;

/** Resource limits of one WebSocketTransport (see RpcServerOptions for the defaults). */
struct TransportLimits
{
    /** A text message larger than this closes its connection with 1009 (message too big). IXWebSocket
        has already buffered it by then; the limit keeps oversized requests away from the JSON parser and
        the request queue. */
    std::size_t maxIncomingMessageBytes;

    /** Bytes queued for one client and not yet handed to IXWebSocket (which buffers at most ~1 MiB
        more). A client that does not read (hung UI/MCP process, debugger breakpoint) is closed with 1008
        when this is exceeded, and its queue is dropped. One message is always accepted into an empty
        queue, whatever its size. */
    std::size_t maxOutgoingQueueBytes;
};

/**
    WebSocket server bound to one host address (127.0.0.1 for the engine).

    Connections are accepted only if the peer is loopback, the Host and Origin headers are allowed and the
    request URI asks for a valid access level (vibe/rpc/ConnectionPolicy.h); others are closed with code 1008
    (policy violation) right after the handshake, before any message of theirs is delivered. Only text messages are
   delivered; binary messages close the connection with 1003, oversized ones with 1009.

    Sending never blocks the caller: every accepted client has a bounded outbound queue drained by its
    own sender thread into IXWebSocket's send buffer (at most ~1 MiB more), which only the connection's
    network thread writes to the socket (on Windows, two threads polling one socket lose wake-ups; see
    cmake/Dependencies.cmake).

    Threading: callbacks run on IXWebSocket's per-connection threads. send/broadcast/closeClient/
    clientCount are thread-safe. stop() (also called by the destructor) closes all connections and joins
    all network and sender threads; callbacks are not invoked after it returns.
*/
class WebSocketTransport final
{
public:
    struct Callbacks
    {
        /** A text message from an accepted client, with the access level the client chose when it
            connected (T-024). Return false to refuse it: the client is then closed with 1008 (e.g. its
            request queue is full). */
        std::function<bool (ClientId, commands::AccessLevel, std::string)> onMessage;

        /** An accepted client disconnected (T-101: its open gestures are closed). Called once per accepted client,
            after its last onMessage. */
        std::function<void (ClientId)> onDisconnect;
    };

    WebSocketTransport (std::string host, int port, TransportLimits limits, Callbacks callbacks);
    ~WebSocketTransport();

    WebSocketTransport (const WebSocketTransport&) = delete;
    WebSocketTransport& operator= (const WebSocketTransport&) = delete;

    /** Binds and starts accepting connections. Port 0 picks a free ephemeral port (see port()).
        Returns an error message on failure. */
    [[nodiscard]] std::optional<std::string> start();

    void stop();

    /** The listening port (the actual one when constructed with port 0); 0 before start(). */
    [[nodiscard]] int port() const noexcept;

    /** Queues a text message for one client; false if it is no longer connected or was just closed
        because its outbound queue overflowed. Never blocks on the network. */
    bool send (ClientId client, std::string message);

    /** T-127: queues a message that is only worth sending now (live data): returns false and sends nothing if the
       client is not connected or has more than maxLiveBacklogBytes unsent. Never closes the client, never blocks. */
    bool sendIfKeepingUp (ClientId client, const std::shared_ptr<const std::string>& message);

    /** About 2 s of live data of one device: a client that lags behind gets current data soon after it catches up. */
    static constexpr std::size_t maxLiveBacklogBytes = 256 * 1024;

    /** Queues a text message for every accepted client. Never blocks on the network. */
    void broadcast (std::string message);

    /** Number of accepted, connected clients. */
    [[nodiscard]] std::size_t clientCount() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
} // namespace vibe::rpc
