#include "vibe/audio/TransportButtons.h"

#include <algorithm>
#include <cctype>

namespace vibe::audio
{
namespace
{
// Mackie Control: note numbers of the transport buttons and of their lights.
constexpr std::uint8_t mackieStop = 0x5D;
constexpr std::uint8_t mackiePlay = 0x5E;
constexpr std::uint8_t mackieRecord = 0x5F;

// HUI: the transport buttons are ports of zone 0x0E. The surface sends zone and port with controllers 0x0F and 0x2F,
// the host lights them with 0x0C and 0x2C. Port value: 0x40 + port = pressed / lit, port alone = released / dark.
constexpr std::uint8_t huiTransportZone = 0x0E;
constexpr std::uint8_t huiStop = 3;
constexpr std::uint8_t huiPlay = 4;
constexpr std::uint8_t huiRecord = 5;
constexpr std::uint8_t huiOn = 0x40;

std::string lowerCase (std::string_view text)
{
    std::string result (text);
    std::transform (result.begin(), result.end(), result.begin(),
                    [] (unsigned char c) { return static_cast<char> (std::tolower (c)); });
    return result;
}

/** True if `text` contains `word` as a whole word (both lower case). */
bool containsWord (const std::string& text, std::string_view word)
{
    const auto isWordCharacter = [&] (std::size_t i)
    { return i < text.size() && std::isalnum (static_cast<unsigned char> (text[i])) != 0; };
    for (auto at = text.find (word); at != std::string::npos; at = text.find (word, at + 1))
        if ((at == 0 || !isWordCharacter (at - 1)) && !isWordCharacter (at + word.size()))
            return true;
    return false;
}

/** A Windows port name: "MIDIIN2 (X)" / "MIDIOUT2 (X)" is port 2 of X, any other name is port 1. */
struct WindowsPort
{
    int number = 1;
    std::string device;
};

WindowsPort windowsPort (std::string_view name, std::string_view prefix)
{
    const auto text = lowerCase (name);
    if (text.starts_with (prefix))
    {
        auto at = prefix.size();
        int number = 0;
        while (at < text.size() && number < 1000 && std::isdigit (static_cast<unsigned char> (text[at])) != 0)
            number = number * 10 + (text[at++] - '0');
        if (number > 1 && text.compare (at, 2, " (") == 0)
        {
            auto device = text.substr (at + 2);
            if (device.ends_with (')'))
                device.pop_back();
            return {number, device};
        }
    }
    return {1, text};
}

/** The same device, although Windows may have cut the longer port name earlier. */
bool sameDevice (const std::string& a, const std::string& b)
{
    return !a.empty() && !b.empty() && (a.starts_with (b) || b.starts_with (a));
}
} // namespace

std::optional<TransportButtonPress> TransportButtonParser::parse (std::span<const std::uint8_t> message) noexcept
{
    if (message.empty())
        return std::nullopt;

    const auto press = [] (TransportButton button, ControlProtocol protocol)
    { return std::optional<TransportButtonPress> ({button, protocol}); };

    switch (message[0])
    {
    case 0xFA: // start
    case 0xFB: // continue
        return press (controlPort ? TransportButton::playPause : TransportButton::start, ControlProtocol::realtime);
    case 0xFC:
        return press (TransportButton::stop, ControlProtocol::realtime);

    case 0xF0: // MMC command: F0 7F <device> 06 <command> ... F7
        if (message.size() < 6 || message[1] != 0x7F || message[3] != 0x06)
            return std::nullopt;
        switch (message[4])
        {
        case 0x01:
            return press (TransportButton::stop, ControlProtocol::mmc);
        case 0x02: // play
        case 0x03: // deferred play
        case 0x09: // pause: a second press goes on, like the button in the UI
            return press (TransportButton::playPause, ControlProtocol::mmc);
        case 0x06: // record strobe
            return press (TransportButton::record, ControlProtocol::mmc);
        case 0x07:
            return press (TransportButton::recordExit, ControlProtocol::mmc);
        default:
            return std::nullopt;
        }

    case 0x90: // Mackie Control: velocity 127 = pressed, 0 = released
        if (!controlPort || message.size() < 3 || message[2] == 0)
            return std::nullopt;
        switch (message[1])
        {
        case mackieStop:
            return press (TransportButton::stop, ControlProtocol::mackie);
        case mackiePlay:
            return press (TransportButton::playPause, ControlProtocol::mackie);
        case mackieRecord:
            return press (TransportButton::record, ControlProtocol::mackie);
        default:
            return std::nullopt;
        }

    case 0xB0: // HUI
        if (!controlPort || message.size() < 3)
            return std::nullopt;
        if (message[1] == 0x0F)
            huiZone = message[2];
        if (message[1] != 0x2F || huiZone != huiTransportZone)
            return std::nullopt;
        switch (message[2])
        {
        case huiOn + huiStop:
            return press (TransportButton::stop, ControlProtocol::hui);
        case huiOn + huiPlay:
            return press (TransportButton::playPause, ControlProtocol::hui);
        case huiOn + huiRecord:
            return press (TransportButton::record, ControlProtocol::hui);
        default:
            return std::nullopt;
        }

    default:
        return std::nullopt;
    }
}

std::vector<ShortMidiMessage> lightMessages (ControlProtocol protocol, TransportLights lights)
{
    const auto velocity = [] (bool on) { return static_cast<std::uint8_t> (on ? 0x7F : 0x00); };
    const auto port = [] (std::uint8_t number, bool on)
    { return static_cast<std::uint8_t> (number + (on ? huiOn : 0)); };

    switch (protocol)
    {
    case ControlProtocol::mackie:
        return {{0x90, mackiePlay, velocity (lights.playing)},
                {0x90, mackieStop, velocity (!lights.playing)},
                {0x90, mackieRecord, velocity (lights.recording)}};
    case ControlProtocol::hui:
        return {{0xB0, 0x0C, huiTransportZone},
                {0xB0, 0x2C, port (huiPlay, lights.playing)},
                {0xB0, 0x2C, port (huiStop, !lights.playing)},
                {0xB0, 0x2C, port (huiRecord, lights.recording)}};
    case ControlProtocol::mmc:
    case ControlProtocol::realtime:
        break;
    }
    return {};
}

bool isControlPortName (std::string_view name)
{
    const auto text = lowerCase (name);
    // Not "mackie" alone: the brand also makes audio interfaces and mixers.
    if (containsWord (text, "mcu") || containsWord (text, "hui") || containsWord (text, "mackie control"))
        return true;

    // Keyboards whose further port carries only controller messages. From general knowledge of these products, not
    // checked against their documentation (docs/decisions/T-190.md); the switch in the preferences corrects a mistake.
    static constexpr std::array<std::string_view, 7> families{
        "keylab", "kl essential", "minilab", "launchkey", "keystation", "oxygen pro", "komplete kontrol"};
    const bool known = std::any_of (families.begin(), families.end(),
                                    [&] (std::string_view f) { return text.find (f) != std::string::npos; });
    return known && (containsWord (text, "daw") || windowsPort (name, "midiin").number > 1);
}

std::optional<std::size_t> matchingOutput (std::string_view input, std::span<const std::string> inputs,
                                           std::span<const std::string> outputs)
{
    const auto wanted = windowsPort (input, "midiin");
    if (wanted.number == 1)
    {
        const auto same = std::find (outputs.begin(), outputs.end(), input);
        if (same == outputs.end())
            return std::nullopt;
        return static_cast<std::size_t> (same - outputs.begin());
    }

    const auto portsOfDevice = [&] (std::span<const std::string> names, std::string_view prefix)
    {
        return std::count_if (names.begin(), names.end(), [&] (const std::string& name)
                              { return sameDevice (windowsPort (name, prefix).device, wanted.device); });
    };
    if (portsOfDevice (inputs, "midiin") != portsOfDevice (outputs, "midiout"))
        return std::nullopt;

    for (std::size_t i = 0; i < outputs.size(); ++i)
        if (const auto port = windowsPort (outputs[i], "midiout");
            port.number == wanted.number && sameDevice (port.device, wanted.device))
            return i;
    return std::nullopt;
}
} // namespace vibe::audio
