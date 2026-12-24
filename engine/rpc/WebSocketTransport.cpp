// IXWebSocket headers first: on Windows they include winsock2.h, which must precede windows.h.
#include <ixwebsocket/IXNetSystem.h>
#include <ixwebsocket/IXWebSocket.h>
#include <ixwebsocket/IXWebSocketServer.h>

#include "WebSocketTransport.h"

#include "vibe/rpc/ConnectionPolicy.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <iterator>
#include <map>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

namespace vibe::rpc
{
namespace
{
constexpr std::uint16_t policyViolation = 1008;
constexpr std::uint16_t unsupportedData = 1003;
constexpr std::uint16_t messageTooBig = 1009;
constexpr std::uint16_t goingAway = 1001;
constexpr std::uint16_t internalError = 1011;
constexpr int bindAttempts = 10;

/** Most bytes IXWebSocket's send buffer of one connection may hold before its sender thread stops
    handing it messages (the rest waits in the bounded outbound queue). */
constexpr std::size_t maxSocketBufferedBytes = 1024 * 1024;
constexpr std::chrono::milliseconds socketDrainPollInterval{2};

#ifdef _WIN32
using NativeSocket = SOCKET;
constexpr NativeSocket invalidSocket = INVALID_SOCKET;
void closeNativeSocket (NativeSocket s)
{
    closesocket (s);
}
#else
using NativeSocket = int;
constexpr NativeSocket invalidSocket = -1;
void closeNativeSocket (NativeSocket s)
{
    ::close (s);
}
#endif

/** Binds a plain TCP socket (without SO_REUSEADDR) to host:port, reads back the bound port and closes it.
    Returns the bound port, or 0 if binding failed. */
int probeBind (const std::string& host, int port)
{
    const NativeSocket s = ::socket (AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == invalidSocket)
        return 0;

    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons (static_cast<std::uint16_t> (port));
    int boundPort = 0;

    if (ix::inet_pton (AF_INET, host.c_str(), &address.sin_addr) == 1 &&
        ::bind (s, reinterpret_cast<const sockaddr*> (&address), sizeof (address)) == 0)
    {
        sockaddr_in bound{};
        socklen_t length = sizeof (bound);
        if (::getsockname (s, reinterpret_cast<sockaddr*> (&bound), &length) == 0)
            boundPort = ix::network_to_host_short (bound.sin_port);
    }

    closeNativeSocket (s);
    return boundPort;
}

/** Port 0: asks the OS for a free port. IXWebSocket cannot report the port it bound, so the server is
    then started on this port; start() retries if another process takes it in between. 0 on failure. */
int findFreePort (const std::string& host)
{
    return probeBind (host, 0);
}

/** IXWebSocket always sets SO_REUSEADDR, which on Windows lets a second process bind a port that is already
    listening (both would receive connections). On Windows the port (fixed, or just probed for port 0) is
    therefore checked again with a plain bind right before listen(); this narrows, but cannot close, the
    window in which another process could take it. Not done elsewhere: there SO_REUSEADDR does not allow that, and a
   plain bind would fail spuriously while old connections are in TIME_WAIT after a restart. */
bool isPortTakenByAnotherListener ([[maybe_unused]] const std::string& host, [[maybe_unused]] int port)
{
#ifdef _WIN32
    return probeBind (host, port) == 0;
#else
    return false;
#endif
}

/** A connection's socket, closed at most once by this transport.

    IXWebSocket treats close() on a socket that is already closing as a request to drop the TCP connection
    at once, without waiting for the peer's close frame. With unread client data left in the kernel buffer
    that drop becomes a reset, so the client may never read our close frame and instead reports a local
    abnormal close (IXWebSocket's default code 1011). Every close therefore goes through closeOnce(). */
struct Connection
{
    explicit Connection (std::weak_ptr<ix::WebSocket> socketToUse)
        : socket (std::move (socketToUse))
    {
    }

    std::weak_ptr<ix::WebSocket> socket;
    std::atomic<bool> closing{false};
    /** T-024: set from the request URI when the connection is accepted; read-only until then. */
    std::atomic<commands::AccessLevel> access{commands::AccessLevel::read};

    /** Starts the closing handshake unless this transport already started one for this connection. */
    void closeOnce (std::uint16_t code, const std::string& reason)
    {
        if (closing.exchange (true))
            return;
        if (const auto s = socket.lock())
            s->close (code, reason);
    }
};

/** An accepted connection: its socket plus the outbound queue drained by its own sender thread. */
struct OutboundClient
{
    explicit OutboundClient (std::shared_ptr<Connection> connectionToUse)
        : connection (std::move (connectionToUse))
        , socket (connection->socket)
    {
    }

    std::shared_ptr<Connection> connection;
    std::weak_ptr<ix::WebSocket> socket;

    std::mutex mutex;
    std::condition_variable wake;
    std::deque<std::shared_ptr<const std::string>> queue; // guarded by mutex
    std::size_t queuedBytes = 0;                          // guarded by mutex
    bool stopping = false;                                // guarded by mutex

    std::atomic<bool> finished{false};
    std::thread sender;

    /** Asks the sender thread to exit; queued messages are dropped. */
    void requestStop()
    {
        {
            const std::lock_guard lock (mutex);
            stopping = true;
            queue.clear();
            queuedBytes = 0;
        }
        wake.notify_all();
    }

    /** Waits until IXWebSocket's send buffer for this connection has room. False if the sender must exit
        (stop requested or socket gone). Polls: IXWebSocket has no "buffer drained" callback, and the wait
        only happens while the client is not keeping up. */
    bool waitForSocketRoom()
    {
        for (;;)
        {
            {
                const auto s = socket.lock();
                if (s == nullptr)
                    return false;
                if (s->bufferedAmount() < maxSocketBufferedBytes)
                    return true;
            }
            std::unique_lock lock (mutex);
            if (wake.wait_for (lock, socketDrainPollInterval, [this] { return stopping; }))
                return false;
        }
    }

    /** Sender thread body. Server-side sends are non-blocking (local IXWebSocket patch, see
        cmake/Dependencies.cmake): sendText only appends to the connection's send buffer and wakes its
        network thread, which is the only thread that polls and writes the socket. A message is handed over
        only while that buffer holds less than maxSocketBufferedBytes, so a client that does not read
        makes this client's queue grow until it overflows. */
    void runSender()
    {
        for (;;)
        {
            if (!waitForSocketRoom())
                break;

            std::shared_ptr<const std::string> message;
            {
                std::unique_lock lock (mutex);
                wake.wait (lock, [this] { return stopping || !queue.empty(); });
                if (stopping)
                    break;
                message = std::move (queue.front());
                queue.pop_front();
                queuedBytes -= message->size();
            }

            const auto s = socket.lock();
            if (s == nullptr)
                break;
            s->sendText (*message);
        }
        finished = true;
    }
};

enum class EnqueueResult
{
    queued,
    overflow,
    closed
};
} // namespace

struct WebSocketTransport::Impl
{
    Impl (std::string hostToUse, int portToUse, TransportLimits limitsToUse, Callbacks callbacksToUse)
        : host (std::move (hostToUse))
        , requestedPort (portToUse)
        , limits (limitsToUse)
        , callbacks (std::move (callbacksToUse))
    {
    }

    std::string host;
    int requestedPort;
    TransportLimits limits;
    Callbacks callbacks;

    std::atomic<int> boundPort{0};
    std::atomic<ClientId> nextClientId{1};
    std::unique_ptr<ix::WebSocketServer> server;
    bool netSystemInitialised = false;

    mutable std::mutex clientsMutex;
    std::map<ClientId, std::shared_ptr<OutboundClient>> clients; // accepted and connected
    std::vector<std::shared_ptr<OutboundClient>> retiredClients; // disconnected; sender not joined yet

    void onConnection (std::weak_ptr<ix::WebSocket> weakSocket,
                       const std::shared_ptr<ix::ConnectionState>& connectionState)
    {
        const auto socket = weakSocket.lock();
        if (socket == nullptr)
            return;

        const ClientId id = nextClientId.fetch_add (1);
        const std::string remoteIp = connectionState->getRemoteIp();
        auto connection = std::make_shared<Connection> (weakSocket);

        // The callback is owned by the socket, so it captures only a weak reference to it.
        socket->setOnMessageCallback (
            [this, id, remoteIp, connection] (const ix::WebSocketMessagePtr& message)
            {
                if (connection->socket.expired())
                    return;

                switch (message->type)
                {
                case ix::WebSocketMessageType::Open:
                {
                    const auto& headers = message->openInfo.headers;
                    const auto origin = headers.find ("Origin");
                    const bool hasOrigin = origin != headers.end();
                    const auto hostHeader = headers.find ("Host");
                    const bool hasHost = hostHeader != headers.end();

                    if (!isLoopbackAddress (remoteIp))
                    {
                        connection->closeOnce (policyViolation, "only loopback connections are allowed");
                        return;
                    }
                    if (!isAllowedHost (hasHost, hasHost ? std::string_view (hostHeader->second) : std::string_view()))
                    {
                        connection->closeOnce (policyViolation, "host not allowed");
                        return;
                    }
                    if (!isAllowedOrigin (hasOrigin,
                                          hasOrigin ? std::string_view (origin->second) : std::string_view()))
                    {
                        connection->closeOnce (policyViolation, "origin not allowed");
                        return;
                    }
                    const auto access = accessLevelFromRequestUri (message->openInfo.uri);
                    if (!access.has_value())
                    {
                        connection->closeOnce (policyViolation,
                                               "invalid access level: use no query, ?access=full or ?access=read");
                        return;
                    }
                    connection->access = *access;

                    accept (id, connection);
                    return;
                }
                case ix::WebSocketMessageType::Message:
                {
                    // Requests that arrive after we started closing this client are dropped unanswered.
                    if (connection->closing.load() || !isAccepted (id))
                        return;
                    if (message->binary)
                    {
                        connection->closeOnce (unsupportedData, "only text messages are supported");
                        return;
                    }
                    if (message->str.size() > limits.maxIncomingMessageBytes)
                    {
                        connection->closeOnce (messageTooBig, "message too big");
                        return;
                    }
                    if (callbacks.onMessage && !callbacks.onMessage (id, connection->access.load(), message->str))
                        connection->closeOnce (policyViolation, "too many pending requests");
                    return;
                }
                case ix::WebSocketMessageType::Close:
                case ix::WebSocketMessageType::Error:
                    retire (id);
                    return;
                case ix::WebSocketMessageType::Ping:
                case ix::WebSocketMessageType::Pong:
                case ix::WebSocketMessageType::Fragment:
                    return;
                }
            });
    }

    void accept (ClientId id, const std::shared_ptr<Connection>& connection)
    {
        std::shared_ptr<OutboundClient> client;
        try
        {
            client = std::make_shared<OutboundClient> (connection);
            client->sender = std::thread ([raw = client.get()] { raw->runSender(); });
        }
        catch (...) // out of memory / threads: refuse this client, never throw into IXWebSocket
        {
            connection->closeOnce (internalError, "cannot serve another client");
            return;
        }

        std::vector<std::shared_ptr<OutboundClient>> finished;
        {
            const std::lock_guard lock (clientsMutex);
            clients.emplace (id, std::move (client));

            // Reap senders of earlier disconnects that have already exited (join returns at once).
            const auto done = std::stable_partition (retiredClients.begin(), retiredClients.end(),
                                                     [] (const auto& c) { return !c->finished.load(); });
            std::move (done, retiredClients.end(), std::back_inserter (finished));
            retiredClients.erase (done, retiredClients.end());
        }
        for (const auto& c : finished)
            c->sender.join();
    }

    /** Removes a disconnected client and stops its sender (joined later, never on a network thread). */
    void retire (ClientId id)
    {
        std::shared_ptr<OutboundClient> client;
        {
            const std::lock_guard lock (clientsMutex);
            const auto it = clients.find (id);
            if (it == clients.end())
                return;
            client = std::move (it->second);
            clients.erase (it);
            retiredClients.push_back (client);
        }
        client->requestStop();
        if (callbacks.onDisconnect)
            callbacks.onDisconnect (id);
    }

    bool isAccepted (ClientId id) const
    {
        const std::lock_guard lock (clientsMutex);
        return clients.find (id) != clients.end();
    }

    std::shared_ptr<OutboundClient> find (ClientId id) const
    {
        const std::lock_guard lock (clientsMutex);
        const auto it = clients.find (id);
        return it != clients.end() ? it->second : nullptr;
    }

    std::vector<std::shared_ptr<OutboundClient>> all() const
    {
        const std::lock_guard lock (clientsMutex);
        std::vector<std::shared_ptr<OutboundClient>> result;
        result.reserve (clients.size());
        for (const auto& [id, client] : clients)
            result.push_back (client);
        return result;
    }

    /** Queues a message; on overflow drops the client's queue and closes it (never blocks). */
    EnqueueResult enqueue (OutboundClient& client, const std::shared_ptr<const std::string>& message)
    {
        bool overflowed = false;
        {
            const std::lock_guard lock (client.mutex);
            if (client.stopping)
                return EnqueueResult::closed;

            const bool fits =
                client.queue.empty() || client.queuedBytes + message->size() <= limits.maxOutgoingQueueBytes;
            if (fits)
            {
                client.queue.push_back (message);
                client.queuedBytes += message->size();
            }
            else
            {
                overflowed = true;
                client.stopping = true;
                client.queue.clear();
                client.queuedBytes = 0;
            }
        }
        client.wake.notify_all();

        if (overflowed)
        {
            // close() does not wait for the peer: it marks the transport as closing, which also ends the
            // network thread's flush of data the client does not read.
            client.connection->closeOnce (policyViolation, "outbound queue limit exceeded (client is not reading)");
            return EnqueueResult::overflow;
        }
        return EnqueueResult::queued;
    }
};

WebSocketTransport::WebSocketTransport (std::string host, int port, TransportLimits limits, Callbacks callbacks)
    : impl (std::make_unique<Impl> (std::move (host), port, limits, std::move (callbacks)))
{
}

WebSocketTransport::~WebSocketTransport()
{
    stop();
}

std::optional<std::string> WebSocketTransport::start()
{
    if (impl->server != nullptr)
        return std::string ("already started");

    if (!impl->netSystemInitialised)
    {
        if (!ix::initNetSystem())
            return std::string ("cannot initialise the network system");
        impl->netSystemInitialised = true;
    }

    std::string lastError = "no attempt made";
    const int attempts = impl->requestedPort == 0 ? bindAttempts : 1;

    for (int attempt = 0; attempt < attempts; ++attempt)
    {
        const int port = impl->requestedPort == 0 ? findFreePort (impl->host) : impl->requestedPort;
        if (port <= 0)
        {
            lastError = "cannot find a free port on " + impl->host;
            continue;
        }
        if (isPortTakenByAnotherListener (impl->host, port))
        {
            lastError = "port " + std::to_string (port) + " is already in use";
            continue;
        }

        auto server = std::make_unique<ix::WebSocketServer> (port, impl->host);
        server->disablePerMessageDeflate();
        server->setOnConnectionCallback (
            [this] (std::weak_ptr<ix::WebSocket> socket, std::shared_ptr<ix::ConnectionState> state)
            { impl->onConnection (std::move (socket), state); });

        const auto [ok, error] = server->listen();
        if (!ok)
        {
            lastError = error;
            continue;
        }

        server->start();
        impl->server = std::move (server);
        impl->boundPort = port;
        return std::nullopt;
    }

    return lastError;
}

void WebSocketTransport::stop()
{
    // Stop the senders first and close every socket: a network thread flushing to a client that does not
    // read returns once its socket is closing, so neither the server's nor our joins below can hang.
    for (const auto& client : impl->all())
    {
        client->requestStop();
        client->connection->closeOnce (goingAway, "server shutting down");
    }

    if (impl->server != nullptr)
    {
        impl->server->stop(); // closes all connections and joins the network threads
        impl->server.reset();
        impl->boundPort = 0;
    }

    std::vector<std::shared_ptr<OutboundClient>> remaining;
    {
        const std::lock_guard lock (impl->clientsMutex);
        for (auto& [id, client] : impl->clients)
            remaining.push_back (std::move (client));
        impl->clients.clear();
        std::move (impl->retiredClients.begin(), impl->retiredClients.end(), std::back_inserter (remaining));
        impl->retiredClients.clear();
    }
    for (const auto& client : remaining)
    {
        client->requestStop();
        if (client->sender.joinable())
            client->sender.join();
    }

    if (impl->netSystemInitialised)
    {
        ix::uninitNetSystem();
        impl->netSystemInitialised = false;
    }
}

int WebSocketTransport::port() const noexcept
{
    return impl->boundPort.load();
}

bool WebSocketTransport::send (ClientId client, std::string message)
{
    const auto target = impl->find (client);
    return target != nullptr &&
           impl->enqueue (*target, std::make_shared<const std::string> (std::move (message))) == EnqueueResult::queued;
}

bool WebSocketTransport::sendIfKeepingUp (ClientId client, const std::shared_ptr<const std::string>& message)
{
    const auto target = impl->find (client);
    if (target == nullptr)
        return false;
    auto unsent = std::size_t{0};
    if (const auto socket = target->socket.lock())
        unsent = socket->bufferedAmount();
    {
        const std::lock_guard lock (target->mutex);
        unsent += target->queuedBytes;
    }
    return unsent <= maxLiveBacklogBytes && impl->enqueue (*target, message) == EnqueueResult::queued;
}

void WebSocketTransport::broadcast (std::string message)
{
    const auto shared = std::make_shared<const std::string> (std::move (message)); // one copy for all clients
    for (const auto& client : impl->all())
        impl->enqueue (*client, shared);
}

std::size_t WebSocketTransport::clientCount() const
{
    const std::lock_guard lock (impl->clientsMutex);
    return impl->clients.size();
}
} // namespace vibe::rpc
