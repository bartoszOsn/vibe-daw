#include "vibe/audio/MidiControllers.h"

#include "vibe/EngineHost.h"

#include <algorithm>
#include <span>
#include <utility>

namespace vibe::audio
{
namespace
{
/** Key in Tracktion's settings file: the user's choices, <CONTROLLERS><PORT name="..." controller="0|1"/>... */
constexpr const char* choicesKey = "vibeMidiControllers";

juce::String deviceIdOf (const juce::MidiDeviceInfo& info)
{
    return "midiin_" + juce::String::toHexString (info.identifier.hashCode()); // as tracktion::PhysicalMidiInputDevice
}

/** The MIDI ports of the system, through JUCE. */
class SystemMidiPorts final : public MidiPortBackend
{
public:
    juce::StringArray inputNames() override
    {
        juce::StringArray names;
        for (const auto& info : juce::MidiInput::getAvailableDevices())
            names.add (info.name);
        return names;
    }

    tracktion::SettingID settingId() const override { return tracktion::SettingID::midiin; }

    bool hasInput (const juce::String& id) override { return identifierOf (id).isNotEmpty(); }

    std::unique_ptr<MidiPortConnection> open (const juce::String& id, juce::MidiInputCallback& callback) override
    {
        const auto identifier = identifierOf (id);
        if (identifier.isEmpty())
            return nullptr;
        auto input = juce::MidiInput::openDevice (identifier, &callback);
        if (input == nullptr)
            return nullptr;
        return std::make_unique<OpenInput> (std::move (input));
    }

    std::unique_ptr<MidiPortConnection> listen (std::shared_ptr<tracktion::MidiInputDevice> device,
                                                juce::MidiInputCallback& callback) override
    {
        auto physical = std::dynamic_pointer_cast<tracktion::PhysicalMidiInputDevice> (std::move (device));
        if (physical == nullptr)
            return nullptr;
        return std::make_unique<Listener> (std::move (physical), callback);
    }

    std::unique_ptr<MidiLightOutput> openLights (const juce::String& inputName) override
    {
        std::vector<std::string> inputs;
        for (const auto& name : inputNames())
            inputs.push_back (name.toStdString());
        const auto available = juce::MidiOutput::getAvailableDevices();
        std::vector<std::string> outputs;
        for (const auto& info : available)
            outputs.push_back (info.name.toStdString());

        const auto index = matchingOutput (inputName.toStdString(), inputs, outputs);
        if (!index)
            return nullptr;
        auto output = juce::MidiOutput::openDevice (available[static_cast<int> (*index)].identifier);
        if (output == nullptr)
            return nullptr;
        return std::make_unique<Lights> (std::move (output));
    }

private:
    class OpenInput final : public MidiPortConnection
    {
    public:
        explicit OpenInput (std::unique_ptr<juce::MidiInput> inputToUse)
            : input (std::move (inputToUse))
        {
            input->start();
        }
        ~OpenInput() override { input->stop(); }

    private:
        const std::unique_ptr<juce::MidiInput> input;
    };

    class Listener final : public MidiPortConnection, private tracktion::PhysicalMidiInputDevice::Listener
    {
    public:
        Listener (std::shared_ptr<tracktion::PhysicalMidiInputDevice> deviceToUse, juce::MidiInputCallback& target)
            : device (std::move (deviceToUse))
            , callback (target)
        {
            device->addListener (this);
        }
        ~Listener() override { device->removeListener (this); } // waits for a callback in progress

    private:
        void handleIncomingMidiMessage (const juce::MidiMessage& message) override
        {
            callback.handleIncomingMidiMessage (nullptr, message);
        }

        const std::shared_ptr<tracktion::PhysicalMidiInputDevice> device;
        juce::MidiInputCallback& callback;
    };

    class Lights final : public MidiLightOutput
    {
    public:
        explicit Lights (std::unique_ptr<juce::MidiOutput> outputToUse)
            : output (std::move (outputToUse))
        {
        }
        void send (const ShortMidiMessage& message) override
        {
            output->sendMessageNow (juce::MidiMessage (message[0], message[1], message[2]));
        }

    private:
        const std::unique_ptr<juce::MidiOutput> output;
    };

    static juce::String identifierOf (const juce::String& id)
    {
        for (const auto& info : juce::MidiInput::getAvailableDevices())
            if (deviceIdOf (info) == id)
                return info.identifier;
        return {};
    }
};

/** Also right when the counter wraps, and in either order (the presses of two ports are not taken in time order). */
std::uint32_t millisecondsBetween (std::uint32_t a, std::uint32_t b)
{
    return std::min (a - b, b - a);
}

/** A MIDI input of the user's list: no per-track device and not Tracktion's "All MIDI Ins". */
bool isPortDevice (const tracktion::MidiInputDevice& device)
{
    return !device.isTrackDevice() && device.getDeviceID() != "all_midi_in";
}
} // namespace

//==============================================================================
void TransportButtonInput::handleIncomingMidiMessage (juce::MidiInput*, const juce::MidiMessage& message)
{
    const auto press = parser.parse (
        std::span (message.getRawData(), static_cast<std::size_t> (std::max (0, message.getRawDataSize()))));
    if (!press)
        return;

    const auto scope = fifo.write (1); // empty if the queue is full
    scope.forEach (
        [&] (int index)
        {
            const bool stops =
                brake != nullptr && (press->button == TransportButton::stop ||
                                     (press->button == TransportButton::playPause && brake->isPlaying()));
            presses[static_cast<std::size_t> (index)] =
                Press{*press, juce::Time::getMillisecondCounter(), PlaybackBrake::Token (stops ? brake : nullptr)};
        });
}

std::optional<TransportButtonInput::Press> TransportButtonInput::take()
{
    std::optional<Press> press;
    const auto scope = fifo.read (1);
    scope.forEach ([&] (int index) { press = std::move (presses[static_cast<std::size_t> (index)]); });
    return press;
}

//==============================================================================
struct MidiControllers::Port
{
    Port (juce::String portId, juce::String portName, bool isController, std::shared_ptr<PlaybackBrake> brake)
        : id (std::move (portId))
        , name (std::move (portName))
        , controller (isController)
        , input (isController, std::move (brake))
    {
    }

    const juce::String id;
    const juce::String name;
    const bool controller;
    /** The Tracktion device listened to (normal input). */
    const tracktion::MidiInputDevice* listenedDevice = nullptr;

    // Lights: only once the port has sent a button in a protocol that has them, so nothing is ever sent to a device
    // that did not identify itself as a controller.
    std::optional<ControlProtocol> lightProtocol;
    bool lightsTried = false;
    std::unique_ptr<MidiLightOutput> lights;
    std::optional<TransportLights> shown;
    std::uint32_t lastPing = 0;

    TransportButtonInput input;
    std::unique_ptr<MidiPortConnection> connection; // last: closed before the rest goes
};

MidiControllers::MidiControllers (tracktion::Engine& engineToUse, MidiPortBackend* testPorts)
    : engine (engineToUse)
    , testBackend (testPorts)
    , systemBackend (std::make_unique<SystemMidiPorts>())
{
    JUCE_ASSERT_MESSAGE_THREAD
    disableControllersInSettings();
    engine.getDeviceManager().addChangeListener (this);
    systemPortsConnection = juce::MidiDeviceListConnection::make ([this] { systemPortsChanged(); });
}

MidiControllers::~MidiControllers()
{
    JUCE_ASSERT_MESSAGE_THREAD
    stopTimer();
    systemPortsConnection.reset();
    engine.getDeviceManager().removeChangeListener (this);
    updateLights ({});
}

MidiPortBackend* MidiControllers::backendOf (const juce::String& id) const
{
    if (testBackend != nullptr && testBackend->hasInput (id))
        return testBackend;
    return systemBackend->hasInput (id) ? systemBackend.get() : nullptr;
}

bool MidiControllers::isController (const juce::String& inputName) const
{
    if (const auto choices = engine.getPropertyStorage().getPropertiesFile().getXmlValue (choicesKey))
        if (const auto* choice = choices->getChildByAttribute ("name", inputName))
            return choice->getBoolAttribute ("controller");
    return isControlPortName (inputName.toStdString());
}

std::string MidiControllers::error (const juce::String& id) const
{
    for (const auto& port : ports)
    {
        if (port->id != id || !port->controller || port->connection != nullptr)
            continue;
        // Tracktion lists an unplugged port until its next scan (up to 4 s, or the end of a recording).
        if (backendOf (id) == nullptr)
            return "The device is not connected. Its buttons work again when it is plugged in.";
        return "The port could not be opened. Another program may be using it: close that program, then switch the "
               "controller off and on again.";
    }
    return {};
}

void MidiControllers::setController (tracktion::MidiInputDevice& input, bool controller)
{
    JUCE_ASSERT_MESSAGE_THREAD

    auto& storage = engine.getPropertyStorage();
    auto choices = storage.getPropertiesFile().getXmlValue (choicesKey);
    if (choices == nullptr)
        choices = std::make_unique<juce::XmlElement> ("CONTROLLERS");
    auto* choice = choices->getChildByAttribute ("name", input.getName());
    if (choice == nullptr)
    {
        choice = choices->createNewChildElement ("PORT");
        choice->setAttribute ("name", input.getName());
    }
    choice->setAttribute ("controller", controller);
    storage.getPropertiesFile().setValue (choicesKey, choices.get());

    sync(); // closes the port here before Tracktion opens it
    if (!controller)
        input.setEnabled (true); // Tracktion opens it in its next device-list update, then sync() listens to it
    storage.flushSettingsToDisk();
}

void MidiControllers::disableControllersInSettings()
{
    auto& storage = engine.getPropertyStorage();
    const auto disable = [&] (MidiPortBackend& backend)
    {
        for (const auto& name : backend.inputNames())
        {
            if (!isController (name))
                continue;
            auto settings = storage.getXmlPropertyItem (backend.settingId(), name);
            if (settings == nullptr)
                settings = std::make_unique<juce::XmlElement> ("SETTINGS");
            else if (!settings->getBoolAttribute ("enabled", true))
                continue;
            settings->setAttribute ("enabled", false);
            storage.setXmlPropertyItem (backend.settingId(), name, *settings);
        }
    };
    disable (*systemBackend);
    if (testBackend != nullptr)
        disable (*testBackend);
}

void MidiControllers::systemPortsChanged()
{
    // Before Tracktion's periodic scan (every 4 s) finds a new control port and opens it.
    disableControllersInSettings();
    // A keyboard unplugged and plugged in again between two scans: Tracktion's list stays the same, but the connection
    // is dead.
    std::erase_if (ports, [this] (const std::unique_ptr<Port>& port)
                   { return port->controller && backendOf (port->id) == nullptr; });
    sync();
}

void MidiControllers::changeListenerCallback (juce::ChangeBroadcaster*)
{
    sync();
}

void MidiControllers::sync()
{
    JUCE_ASSERT_MESSAGE_THREAD

    std::vector<std::shared_ptr<tracktion::MidiInputDevice>> devices;
    for (const auto& device : engine.getDeviceManager().getMidiInDevices())
        if (device != nullptr && isPortDevice (*device))
            devices.push_back (device);

    std::erase_if (ports,
                   [&] (const std::unique_ptr<Port>& port)
                   {
                       return std::none_of (devices.begin(), devices.end(),
                                            [&] (const auto& device)
                                            {
                                                return device->getDeviceID() == port->id &&
                                                       port->controller == isController (device->getName()) &&
                                                       (port->controller ||
                                                        (device->isEnabled() && device.get() == port->listenedDevice));
                                            });
                   });

    for (const auto& device : devices)
    {
        const bool controller = isController (device->getName());
        if (controller)
            device->setEnabled (false); // nothing if disableControllersInSettings() came first (the normal case)
        else if (!device->isEnabled())
            continue;

        const auto id = device->getDeviceID();
        auto existing = std::find_if (ports.begin(), ports.end(), [&] (const auto& p) { return p->id == id; });
        if (existing == ports.end())
            existing = ports.insert (
                existing, std::make_unique<Port> (id, device->getName(), controller, playbackBrake (engine)));

        auto& port = **existing;
        if (port.connection != nullptr)
            continue;
        auto* backend = backendOf (id);
        if (backend == nullptr)
            continue; // just unplugged
        if (controller)
        {
            port.connection = backend->open (id, port.input);
        }
        else
        {
            port.listenedDevice = device.get();
            port.connection = backend->listen (device, port.input);
        }
    }

    if (ports.empty())
        stopTimer();
    else if (!isTimerRunning())
        startTimer (pollMilliseconds);
}

bool MidiControllers::isDuplicate (const TransportButtonInput::Press& press, const Port& port) const
{
    if (!lastPress || millisecondsBetween (press.milliseconds, lastPress->milliseconds) >= duplicateMilliseconds)
        return false;
    const auto& last = lastPress->press;
    if (lastPress->port == &port && last.protocol == press.press.protocol)
        return false;

    // A keyboard may send its play button as MIDI start on the notes port too. If that came first and did nothing
    // (playback was running), the play/pause press still has to pause.
    if (last.button == TransportButton::start && press.press.button == TransportButton::playPause)
        return !lastPress->whilePlaying;
    if (last.button == TransportButton::playPause && press.press.button == TransportButton::start)
        return true;
    return last.button == press.press.button;
}

void MidiControllers::timerCallback()
{
    std::vector<std::pair<TransportButton, PlaybackBrake::Token>> buttons;
    for (const auto& port : ports)
    {
        while (auto next = port->input.take())
        {
            const auto protocol = next->press.protocol;
            if (protocol == ControlProtocol::mackie || protocol == ControlProtocol::hui)
            {
                port->lightProtocol = protocol;
                port->shown.reset(); // some controllers switch a light themselves: always set it after a press
            }

            if (isDuplicate (*next, *port))
                continue;
            lastPress = LastPress{next->press, next->milliseconds, port.get(), playing};
            buttons.emplace_back (next->press.button, std::move (next->stop));
        }
    }

    if (buttonHandler)
        for (auto& [button, stop] : buttons)
            buttonHandler (button, std::move (stop));
}

void MidiControllers::updateLights (TransportLights lights)
{
    JUCE_ASSERT_MESSAGE_THREAD
    playing = lights.playing;
    for (const auto& port : ports)
    {
        if (!port->lightProtocol)
            continue;
        if (!std::exchange (port->lightsTried, true))
            if (auto* backend = backendOf (port->id))
                port->lights = backend->openLights (port->name);
        if (port->lights == nullptr)
            continue;

        if (port->shown != lights)
        {
            for (const auto& message : lightMessages (*port->lightProtocol, lights))
                port->lights->send (message);
            port->shown = lights;
        }

        const auto now = juce::Time::getMillisecondCounter();
        if (port->lightProtocol == ControlProtocol::hui && now - port->lastPing >= huiPingMilliseconds)
        {
            port->lights->send (huiPing);
            port->lastPing = now;
        }
    }
}
} // namespace vibe::audio
