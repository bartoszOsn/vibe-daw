#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace vibe::audio
{
/** T-190: a transport button of a MIDI keyboard. What a press does is decided when it runs
    (commands::commandForTransportButton), because playPause and record depend on the transport state. */
enum class TransportButton
{
    playPause,
    start, ///< MIDI start/continue from a normal input: starts playback, does nothing while playing or recording
    stop,
    record,
    recordExit, ///< MMC only: ends a recording, does nothing otherwise
};

/** The MIDI protocol a button press arrived in (docs/decisions/T-190.md has the messages and their sources). */
enum class ControlProtocol
{
    mackie,  ///< Mackie Control (MCU): notes 93-95 on channel 1
    hui,     ///< Mackie HUI: controllers 0x0F (zone) and 0x2F (port) on channel 1
    mmc,     ///< MIDI Machine Control (sysex)
    realtime ///< MIDI start, continue and stop
};

struct TransportButtonPress
{
    TransportButton button = TransportButton::playPause;
    ControlProtocol protocol = ControlProtocol::mackie;

    bool operator== (const TransportButtonPress&) const = default;
};

/**
    Finds transport button presses in the messages of one MIDI port. Used on the port's MIDI thread: no allocation,
    locks or I/O. Button releases give nothing.

    MCU and HUI use notes and controllers a musician can play, so they are only read on a control port
    (`controlPort`); MMC and MIDI start/stop are read on every port. MIDI start and continue are playPause on a control
    port and only `start` on any other: a drum machine or sequencer that is being recorded sends them too.
*/
class TransportButtonParser final
{
public:
    explicit TransportButtonParser (bool isControlPort) noexcept
        : controlPort (isControlPort)
    {
    }

    /** `message`: one complete MIDI message. */
    [[nodiscard]] std::optional<TransportButtonPress> parse (std::span<const std::uint8_t> message) noexcept;

private:
    const bool controlPort;
    int huiZone = -1; // the last zone selected with controller 0x0F
};

/** The transport state shown by the button lights. */
struct TransportLights
{
    bool playing = false;
    bool recording = false;

    bool operator== (const TransportLights&) const = default;
};

using ShortMidiMessage = std::array<std::uint8_t, 3>;

/** The messages that set the play, stop and record lights of a controller; empty for protocols without lights (MMC,
    MIDI start/stop). Stop is lit while not playing. */
[[nodiscard]] std::vector<ShortMidiMessage> lightMessages (ControlProtocol protocol, TransportLights lights);

/** The "are you there" message a HUI expects about once per second from its host. For any other device it is a
    note-off of a note that is not on. */
inline constexpr ShortMidiMessage huiPing{0x90, 0x00, 0x00};

/** True if an input port with this name is the control (DAW) port of a keyboard, so it acts as a controller without
    any setup: named MCU, HUI or Mackie Control; or the DAW port, or a further Windows port ("MIDIIN2 (...)"), of a
   keyboard family known to have one. A further port of an unknown device stays a normal input, because it may be the
   second socket of a MIDI interface with a keyboard on it. */
[[nodiscard]] bool isControlPortName (std::string_view name);

/** Index in `outputs` of the port that belongs to the input `input` (for the lights): the same name, or for
    "MIDIIN2 (X)" the output "MIDIOUT2 (X)" if X has as many outputs as inputs (else the numbers do not match).
    Windows cuts port names at 31 characters, so X may be cut shorter in one of them. */
[[nodiscard]] std::optional<std::size_t> matchingOutput (std::string_view input, std::span<const std::string> inputs,
                                                         std::span<const std::string> outputs);
} // namespace vibe::audio
