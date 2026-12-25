#pragma once

#include "vibe/audio/PlaybackBrake.h"
#include "vibe/audio/TransportButtons.h"

#include <tracktion_engine/tracktion_engine.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace vibe::audio
{
/** An open MIDI input port (or a listener on one); messages arrive until it is destroyed. */
class MidiPortConnection
{
public:
    virtual ~MidiPortConnection() = default;
};

/** An open MIDI output port that sets the button lights of a controller. */
class MidiLightOutput
{
public:
    virtual ~MidiLightOutput() = default;
    virtual void send (const ShortMidiMessage& message) = 0;
};

/** Where MidiControllers gets its ports from: the MIDI ports of the system, or the virtual ports of the test devices
    (TestDevices.h). `id` is Tracktion's device id (midi.listInputs). Message thread. */
class MidiPortBackend
{
public:
    virtual ~MidiPortBackend() = default;

    /** The names of the input ports that exist now (Tracktion keeps its device settings by name). */
    [[nodiscard]] virtual juce::StringArray inputNames() = 0;
    /** The Tracktion setting that holds the settings of these inputs. */
    [[nodiscard]] virtual tracktion::SettingID settingId() const = 0;
    [[nodiscard]] virtual bool hasInput (const juce::String& id) = 0;
    /** Opens an input that Tracktion does not have open; nullptr if that fails (e.g. another program has it). */
    [[nodiscard]] virtual std::unique_ptr<MidiPortConnection> open (const juce::String& id,
                                                                    juce::MidiInputCallback& callback) = 0;
    /** Listens to an input Tracktion has open. */
    [[nodiscard]] virtual std::unique_ptr<MidiPortConnection>
    listen (std::shared_ptr<tracktion::MidiInputDevice> device, juce::MidiInputCallback& callback) = 0;
    /** The output that belongs to the input (matchingOutput), nullptr if there is none or it does not open. */
    [[nodiscard]] virtual std::unique_ptr<MidiLightOutput> openLights (const juce::String& inputName) = 0;
};

/** The button presses of one MIDI port, from its MIDI thread to the message thread: handleIncomingMidiMessage() only
    parses the message and writes to a lock-free queue (no allocation, locks or I/O; a full queue drops the press). */
class TransportButtonInput final : public juce::MidiInputCallback
{
public:
    struct Press
    {
        TransportButtonPress press;
        std::uint32_t milliseconds = 0; ///< juce::Time::getMillisecondCounter() at arrival
        PlaybackBrake::Token stop;      ///< T-207: set if the press stopped or paused playback when it arrived
    };

    static constexpr int queueCapacity = 64;

    /** `brakeToUse`: T-207, stops playback if the message thread is too busy to; may be nullptr. */
    explicit TransportButtonInput (bool isControlPort, std::shared_ptr<PlaybackBrake> brakeToUse = nullptr)
        : parser (isControlPort)
        , brake (std::move (brakeToUse))
    {
    }

    /** MIDI thread (one per port). */
    void handleIncomingMidiMessage (juce::MidiInput* source, const juce::MidiMessage& message) override;

    /** Message thread: the oldest press not taken yet. */
    [[nodiscard]] std::optional<Press> take();

private:
    TransportButtonParser parser;
    const std::shared_ptr<PlaybackBrake> brake;
    juce::AbstractFifo fifo{queueCapacity};
    std::array<Press, static_cast<std::size_t> (queueCapacity)> presses{};
};

/**
    T-190: the transport buttons of MIDI keyboards.

    A MIDI input is either a normal input (Tracktion has it open, notes reach the tracks) or a *controller*: a control
    port that carries only buttons and faders. A controller is disabled in Tracktion and opened here instead, so its
    messages can never sound, reach a track (also not through "All MIDI inputs") or be recorded. Which ports are
    controllers follows from their name (isControlPortName) unless the user chose (setController; stored by port name
    in the engine settings, like Tracktion's enabled state).

    Buttons are found in controllers (every protocol) and in enabled normal inputs (only MMC and MIDI start/stop, which
    cannot be notes). A timer on the message thread passes them to the button handler (rpc::RpcServer, which runs the
    transport.* commands). The same button from two ports or in two protocols within duplicateMilliseconds is one
    press: some keyboards send a button in more than one way (also as MIDI start on the notes port, see isDuplicate).

    Owned by the EngineHost, created before tracktion::DeviceManager::initialise() so that Tracktion never opens a
    controller. Message thread.
*/
class MidiControllers final : private juce::ChangeListener, private juce::Timer
{
public:
    static constexpr int pollMilliseconds = 10;
    static constexpr std::uint32_t duplicateMilliseconds = 100;
    static constexpr std::uint32_t huiPingMilliseconds = 1000;

    /** `testPorts`: virtual ports of the test devices besides the system's ports; may be nullptr. */
    MidiControllers (tracktion::Engine& engine, MidiPortBackend* testPorts);
    ~MidiControllers() override;

    MidiControllers (const MidiControllers&) = delete;
    MidiControllers& operator= (const MidiControllers&) = delete;

    [[nodiscard]] bool isController (const juce::String& inputName) const;

    /** Why the controller with this id does not work (unplugged, or it could not be opened); empty if it does. */
    [[nodiscard]] std::string error (const juce::String& id) const;

    /** Makes the input a controller, or a normal input that is enabled in Tracktion. Stored. Setting a controller again
        tries again to open it if that failed. */
    void setController (tracktion::MidiInputDevice& input, bool controller);

    /** Called on the message thread for every press, never from inside another call of this class. A token comes with a
        press that stopped or paused playback when it arrived (T-207): hold it until that is done. */
    using ButtonHandler = std::function<void (TransportButton, PlaybackBrake::Token)>;
    void setButtonHandler (ButtonHandler handler) { buttonHandler = std::move (handler); }

    /** Shows the transport state on the controllers that have sent an MCU or HUI button; call it regularly. */
    void updateLights (TransportLights lights);

private:
    struct Port;

    void changeListenerCallback (juce::ChangeBroadcaster*) override; // Tracktion's device lists changed
    void timerCallback() override;
    void systemPortsChanged();
    /** Stores every controller as disabled in Tracktion's settings, so a device Tracktion creates later starts so. */
    void disableControllersInSettings();
    /** Opens and closes ports to match Tracktion's device list and the choices. */
    void sync();
    [[nodiscard]] MidiPortBackend* backendOf (const juce::String& id) const;
    /** True if the press is the last one again, sent on another port or in another protocol. */
    [[nodiscard]] bool isDuplicate (const TransportButtonInput::Press& press, const Port& port) const;

    tracktion::Engine& engine;
    MidiPortBackend* const testBackend;
    const std::unique_ptr<MidiPortBackend> systemBackend;
    std::vector<std::unique_ptr<Port>> ports;
    ButtonHandler buttonHandler;

    struct LastPress
    {
        TransportButtonPress press;
        std::uint32_t milliseconds = 0;
        const Port* port = nullptr; // only compared, may be gone
        bool whilePlaying = false;
    };
    std::optional<LastPress> lastPress;
    bool playing = false; // as of the last updateLights()
    juce::MidiDeviceListConnection systemPortsConnection;
};
} // namespace vibe::audio
