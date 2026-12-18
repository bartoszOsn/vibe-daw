#include "vibe/rpc/ConnectionPolicy.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <string>

namespace vibe::rpc
{
namespace
{
bool startsWith (std::string_view text, std::string_view prefix) noexcept
{
    return text.substr (0, prefix.size()) == prefix;
}

bool endsWith (std::string_view text, std::string_view suffix) noexcept
{
    return text.size() >= suffix.size() && text.substr (text.size() - suffix.size()) == suffix;
}

/** Dotted-quad IPv4 address whose first octet is 127 (strict: four decimal octets 0..255). */
bool isLoopbackIPv4 (std::string_view address) noexcept
{
    std::array<int, 4> octets{};
    std::size_t index = 0;
    std::size_t digits = 0;
    int value = 0;

    for (const char c : address)
    {
        if (c == '.')
        {
            if (digits == 0 || index >= 3)
                return false;
            octets[index++] = value;
            value = 0;
            digits = 0;
            continue;
        }
        if (c < '0' || c > '9' || digits >= 3)
            return false;
        value = value * 10 + (c - '0');
        ++digits;
        if (value > 255)
            return false;
    }

    if (digits == 0 || index != 3)
        return false;
    octets[3] = value;
    return octets[0] == 127;
}

std::string toLower (std::string_view text)
{
    std::string result (text);
    std::transform (result.begin(), result.end(), result.begin(),
                    [] (unsigned char c) { return static_cast<char> (std::tolower (c)); });
    return result;
}

/** True if `port` is empty or decimal digits only. */
bool isPort (std::string_view port) noexcept
{
    return port.size() <= 5 && std::all_of (port.begin(), port.end(), [] (char c) { return c >= '0' && c <= '9'; });
}

/** "*.localhost" label syntax: letters, digits, '-' and '.' (no empty labels). */
bool isLocalhostSubdomain (std::string_view host) noexcept
{
    constexpr std::string_view suffix = ".localhost";
    if (!endsWith (host, suffix) || host.size() == suffix.size())
        return false;

    const auto labels = host.substr (0, host.size() - suffix.size());
    if (labels.front() == '.' || labels.back() == '.' || labels.find ("..") != std::string_view::npos)
        return false;

    return std::all_of (labels.begin(), labels.end(), [] (char c)
                        { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '.'; });
}
} // namespace

bool isLoopbackAddress (std::string_view address) noexcept
{
    if (address == "::1" || address == "0:0:0:0:0:0:0:1")
        return true;

    for (const std::string_view mapped : {std::string_view ("::ffff:"), std::string_view ("::FFFF:")})
        if (startsWith (address, mapped))
            return isLoopbackIPv4 (address.substr (mapped.size()));

    return isLoopbackIPv4 (address);
}

bool isAllowedOrigin (bool hasOrigin, std::string_view origin) noexcept
{
    if (!hasOrigin)
        return true;

    try
    {
        const auto lower = toLower (origin);
        std::string_view rest (lower);

        bool knownScheme = false;
        for (const std::string_view scheme : {"http://", "https://", "ws://", "wss://"})
        {
            if (startsWith (rest, scheme))
            {
                rest.remove_prefix (scheme.size());
                knownScheme = true;
                break;
            }
        }
        if (!knownScheme)
            return false; // includes the opaque origin "null"

        // An Origin is scheme://host[:port] - no path, query, fragment or credentials.
        if (rest.find_first_of ("/?#@") != std::string_view::npos)
            return false;

        std::string_view host = rest;
        std::string_view port;

        if (startsWith (rest, "["))
        {
            const auto close = rest.find (']');
            if (close == std::string_view::npos)
                return false;
            host = rest.substr (0, close + 1);
            const auto after = rest.substr (close + 1);
            if (!after.empty())
            {
                if (after.front() != ':')
                    return false;
                port = after.substr (1);
            }
        }
        else if (const auto colon = rest.find (':'); colon != std::string_view::npos)
        {
            host = rest.substr (0, colon);
            port = rest.substr (colon + 1);
        }

        if (!isPort (port))
            return false;

        return host == "localhost" || host == "127.0.0.1" || host == "[::1]" || isLocalhostSubdomain (host);
    }
    catch (...)
    {
        return false; // allocation failure
    }
}

bool isAllowedHost (bool hasHost, std::string_view host) noexcept
{
    if (!hasHost)
        return false;

    try
    {
        const auto lower = toLower (host);
        std::string_view name (lower);
        std::string_view port;

        if (startsWith (name, "["))
        {
            const auto close = name.find (']');
            if (close == std::string_view::npos)
                return false;
            const auto after = name.substr (close + 1);
            name = name.substr (0, close + 1);
            if (!after.empty())
            {
                if (after.front() != ':')
                    return false;
                port = after.substr (1);
                if (port.empty())
                    return false;
            }
        }
        else if (const auto colon = name.find (':'); colon != std::string_view::npos)
        {
            port = name.substr (colon + 1);
            name = name.substr (0, colon);
            if (port.empty())
                return false;
        }

        if (!isPort (port))
            return false;

        return name == "127.0.0.1" || name == "localhost" || name == "[::1]";
    }
    catch (...)
    {
        return false; // allocation failure
    }
}
} // namespace vibe::rpc
