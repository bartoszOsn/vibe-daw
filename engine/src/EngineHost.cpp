#include "vibe/EngineHost.h"

#include "vibe/EngineInfo.h"
#include "vibe/FolderDeleter.h"
#include "vibe/Paths.h"
#include "vibe/SettingsFile.h"
#include "vibe/audio/AudioDeviceSettings.h"
#include "vibe/audio/BuiltinDrumSynth.h"
#include "vibe/audio/BuiltinEffects.h"
#include "vibe/audio/BuiltinSampler.h"
#include "vibe/audio/BuiltinSynth.h"
#include "vibe/audio/InstrumentLayers.h"
#include "vibe/audio/LevelMeter.h"
#include "vibe/audio/LiveNoteInput.h"
#include "vibe/audio/MidiControllers.h"
#include "vibe/audio/NullAudioDevice.h"
#include "vibe/audio/PlaybackBrake.h"
#include "vibe/audio/SignalTap.h"
#include "vibe/audio/TestDevices.h"
#include "vibe/audio/TrackFader.h"
#include "vibe/model/ClipJoin.h"
#include "vibe/model/Devices.h"
#include "vibe/model/Metronome.h"
#include "vibe/model/StretchedAudio.h"
#include "vibe/model/TrackInputs.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

// Not part of Tracktion's public header: declares EditNodeBuilder::insertOptionalLastStageNode (T-050 master meter).
#include <tracktion_engine/playback/graph/tracktion_EditNodeBuilder.h>

namespace vibe
{
namespace
{
/** T-110: makes Tracktion's start-up MIDI device-list update a single one. Every MIDI device-list update rebuilds
    the playback contexts' devices, which discards a recording in progress (model/Recording.h), and the first one
    used to ask for more:
    - Vibe sends nothing to MIDI outputs (no MIDI output feature), so Tracktion's MIDI outputs stay disabled (never
      opened). Tracktion enables every new MIDI output and opens it in each update; an output that fails to open (on
      Windows CI the "Microsoft GS Wavetable Synth") is disabled again, which makes Tracktion update once more. It
      keeps the enabled state per output name in its settings (MidiOutputDevice::loadProps): stored here as disabled
      for every output present now, before the first update creates them; Tracktion is also stopped from enabling a
      default output (hasEnabledMidiDefaultDevs) and from picking a default output.
    - Tracktion picks a default MIDI input when the stored one is missing (DeviceManager::checkDefaultDevicesAreValid),
      which stores it and updates once more (setDefaultMidiInDevice). Vibe does not use Tracktion's default MIDI input
      (tracks name their input), so it is stored as "All MIDI Ins", which always exists and which Vibe never disables.
    A MIDI output plugged in later is still enabled by Tracktion (its own device-list update happens anyway). */
void prepareMidiDeviceSettings (tracktion::Engine& engine)
{
    auto& storage = engine.getPropertyStorage();
    for (const auto& info : juce::MidiOutput::getAvailableDevices())
    {
        auto settings = storage.getXmlPropertyItem (tracktion::SettingID::midiout, info.name);
        if (settings == nullptr)
            settings = std::make_unique<juce::XmlElement> ("SETTINGS");
        else if (!settings->getBoolAttribute ("enabled", true))
            continue;
        settings->setAttribute ("enabled", false);
        storage.setXmlPropertyItem (tracktion::SettingID::midiout, info.name, *settings);
    }
    storage.setProperty (tracktion::SettingID::hasEnabledMidiDefaultDevs, true);
    storage.setProperty (tracktion::SettingID::defaultMidiOutDevice, juce::String());
    storage.setProperty (tracktion::SettingID::defaultMidiInDevice, juce::String (model::allMidiInputsId));
}

/** Never opens an audio/MIDI device on its own; device setup is explicit (EngineHost). System audio device types
    are offered only to AudioDeviceMode::system; otherwise the engine never touches audio hardware. A beat is
    always a quarter note. */
struct VibeEngineBehaviour final : tracktion::EngineBehaviour
{
    explicit VibeEngineBehaviour (bool offerSystemAudioDevices)
        : systemAudioDevices (offerSystemAudioDevices)
    {
    }

    bool autoInitialiseDeviceManager() override { return false; }
    bool addSystemAudioIODeviceTypes() override { return systemAudioDevices; }
    // Commands count positions and tempo in quarter notes whatever the time signature (as Ableton Live does;
    // ADR-021). Tracktion's default makes a beat the time signature's denominator (an eighth note in 6/8).
    bool lengthOfOneBeatDependsOnTimeSignature() override { return false; }
    // New audio clips play their file directly (IDs::proxyAllowed = false). With proxies allowed, Tracktion
    // v3.2.0 builds a WaveNode for the clip, whose Lagrange resampler runs even at 1:1 and is not latency
    // compensated (output 2 samples late), and whose file position rounds negative times towards zero (the
    // block in which the clip starts is resampled at a ratio != 1: an audible ~6 ms onset glitch). Without a
    // proxy the clip gets a WaveNodeRealTime, which compensates the resampler latency: sample-exact at 1:1
    // (T-022, ADR in DECISIONS.md). Edits opened from disk get the same flag (model::useDirectAudioPlayback).
    ClipDefaults getClipDefaults() override
    {
        ClipDefaults defaults;
        defaults.useProxyFile = false;
        return defaults;
    }

    // T-077: automation follows the exact curve (Tracktion's "hi-res" AutomationIterator, which evaluates the
    // segment at the requested time). The default pre-samples the curve every 10 ms and skips steps smaller than
    // 1/256 of the parameter's range (0.4 dB of a volume fader), which is too coarse for volume automation.
    bool interpolateAutomation() override { return false; }

    // The master's device chain (T-049) may hold as many plugins as a track's (devices + fader; Tracktion's
    // default master limit is 4).
    tracktion::EditLimits getEditLimits() override
    {
        auto limits = tracktion::EngineBehaviour::getEditLimits();
        limits.maxNumMasterPlugins = limits.maxPluginsOnTrack;
        return limits;
    }

    /** T-106: headless engines (tests, `--headless`; no system audio device) start no real-time threads. Tracktion's
        graph worker threads (one per further CPU, SCHED_RR 99 on Linux) and a real-time audio thread spin-wait on
        state the message thread writes (seqlocks, spin locks such as CRASH_TRACER's); a message thread preempted
        by one of them in such a section cannot run again on that CPU until the kernel throttles real-time threads
        (~950 ms on Linux), which froze A/B toggles and playback on loaded machines. With one CPU the audio thread
        (the null device's, normal priority) processes the whole graph itself; offline renders do too.
        T-113 patched CRASH_TRACER to record nothing (no lock). Headless engines still use one CPU: the workers keep
        other pure spin waits on locks the message thread takes (T-111, post-MVP); T-113 caught a worker spinning in
        VolumeAndPanPlugin::getVCAPosDelta (vcaTrackLock, a RealTimeSpinLock) while the message thread held it in
        refreshVCATrack during a graph rebuild (~950 ms stall, about 1 run in 40 on one CPU). */
    int getNumberOfCPUsToUseForAudio() override
    {
        return systemAudioDevices ? tracktion::EngineBehaviour::getNumberOfCPUsToUseForAudio() : 1;
    }

    /** The master output meter of this engine (T-050); see masterOutputMeter(). */
    const std::shared_ptr<audio::LevelMeter> masterMeter = std::make_shared<audio::LevelMeter>();
    /** The audio device selection of this engine (T-070), owned by the EngineHost; see audioDeviceSettings(). */
    audio::AudioDeviceSettings* deviceSettings = nullptr;
    /** The stretched audio of this engine (T-132), owned by the EngineHost; see stretchedAudioCache(). */
    model::StretchedAudioCache* stretchedAudio = nullptr;
    /** T-215, owned by the EngineHost; see folderDeleter(). */
    FolderDeleter* deleter = nullptr;
    /** The live notes of this engine's open projects (T-125); see liveNoteInputs(). */
    audio::LiveNoteInputs liveNotes;
    /** T-127; see deviceTaps() and masterSignalTap(). */
    audio::DeviceTaps taps;
    const std::shared_ptr<audio::SignalTap> masterTap =
        std::make_shared<audio::SignalTap> (audio::SignalTap::Signals::output);
    /** T-190, owned by the EngineHost; see midiControllers(). */
    audio::MidiControllers* controllers = nullptr;
    /** T-207; see playbackBrake(). */
    const std::shared_ptr<audio::PlaybackBrake> brake = std::make_shared<audio::PlaybackBrake>();

private:
    const bool systemAudioDevices;
};

/** Property storage that keeps settings in a caller-chosen folder (or the platform default). */
class VibePropertyStorage final : public tracktion::PropertyStorage
{
public:
    VibePropertyStorage (const juce::String& appName, juce::File folder)
        : tracktion::PropertyStorage (appName)
        , settingsFolder (std::move (folder))
    {
    }

    juce::File getAppPrefsFolder() override
    {
        if (settingsFolder == juce::File())
        {
            // Tracktion's default folder, with HOME honoured on macOS (T-103, vibe::userApplicationDataDirectory).
            auto folder = userApplicationDataDirectory().getChildFile (getApplicationName());
            if (!folder.isDirectory())
                folder.createDirectory();
            return folder;
        }

        if (!settingsFolder.isDirectory())
            settingsFolder.createDirectory();

        return settingsFolder;
    }

    juce::String getApplicationVersion() override { return vibe::versionString(); }

    juce::PropertiesFile& getPropertiesFile() override
    {
        if (settingsFile == nullptr)
            settingsFile = std::make_unique<SettingsFile> (getAppPrefsFolder().getChildFile ("Settings.xml"));
        return *settingsFile;
    }

    // The settings file is written 2 s after a change (and on destruction); callers that must not lose a change
    // to a crash or kill (the plugin catalogue after a scan, T-039) flush it explicitly. Waits for the disk;
    // storeSettings() (SettingsFile.h) does not.
    void flushSettingsToDisk() override
    {
        (void)getPropertiesFile(); // creates it
        settingsFile->store (SettingsFile::Wait::forFile);
    }

private:
    juce::File settingsFolder;
    std::unique_ptr<SettingsFile> settingsFile;
};

//==============================================================================
// T-098: access to two private juce::TimeSliceThread members of Tracktion v3.2.0 that have no accessor:
// AudioFileCache::backgroundReaderThread ("Preview Buffer") and BufferedAudioFileManager::readThread ("Audio file
// decompressing"). Both stop in their destructor with a 2 s kill (~TimeSliceThread -> stopThread (2000)), like the
// thumbnail cache thread (T-097), and both start when a FLAC (any non-WAV/AIFF) clip plays.
//
// Access checking does not apply to names in explicit template instantiations ([temp.spec] in C++20), so
// PrivateMember below hands out a pointer-to-member through a friend function found by argument-dependent lookup.
// Standard C++ (GCC, Clang, MSVC), no change to Tracktion's sources; if Tracktion renames or retypes a member, this
// fails to compile instead of misbehaving. Alternative considered: patching Tracktion's sources (none are patched
// yet; it is a JUCE module, so the patch would have to copy the module into the build tree).
template <typename Tag, typename Tag::Type member>
struct PrivateMember
{
    friend typename Tag::Type memberPointer (Tag) { return member; }
};

struct PreviewBufferThreadTag
{
    using Type = juce::TimeSliceThread tracktion::AudioFileCache::*;
    friend Type memberPointer (PreviewBufferThreadTag);
};
template struct PrivateMember<PreviewBufferThreadTag, &tracktion::AudioFileCache::backgroundReaderThread>;

struct DecompressingThreadTag
{
    using Type = juce::TimeSliceThread tracktion::BufferedAudioFileManager::*;
    friend Type memberPointer (DecompressingThreadTag);
};
template struct PrivateMember<DecompressingThreadTag, &tracktion::BufferedAudioFileManager::readThread>;

/** What juce::Thread::stopThread() does, minus killing the thread on a timeout. A TimeSliceThread leaves its loop
    after the time slice it may be running, or at once when it is waiting for the next one. */
bool stopTimeSliceThread (juce::TimeSliceThread& thread, int timeoutMilliseconds)
{
    if (!thread.isThreadRunning())
        return true;

    thread.signalThreadShouldExit();
    thread.notify();
    return thread.waitForThreadToExit (timeoutMilliseconds);
}
} // namespace

const audio::LevelMeter* masterOutputMeter (tracktion::Engine& engine) noexcept
{
    const auto* behaviour = dynamic_cast<const VibeEngineBehaviour*> (&engine.getEngineBehaviour());
    return behaviour != nullptr ? behaviour->masterMeter.get() : nullptr;
}

audio::AudioDeviceSettings* audioDeviceSettings (tracktion::Engine& engine) noexcept
{
    auto* behaviour = dynamic_cast<VibeEngineBehaviour*> (&engine.getEngineBehaviour());
    return behaviour != nullptr ? behaviour->deviceSettings : nullptr;
}

model::StretchedAudioCache* stretchedAudioCache (tracktion::Engine& engine) noexcept
{
    auto* behaviour = dynamic_cast<VibeEngineBehaviour*> (&engine.getEngineBehaviour());
    return behaviour != nullptr ? behaviour->stretchedAudio : nullptr;
}

FolderDeleter* folderDeleter (tracktion::Engine& engine) noexcept
{
    auto* behaviour = dynamic_cast<VibeEngineBehaviour*> (&engine.getEngineBehaviour());
    return behaviour != nullptr ? behaviour->deleter : nullptr;
}

audio::LiveNoteInputs* liveNoteInputs (tracktion::Engine& engine) noexcept
{
    auto* behaviour = dynamic_cast<VibeEngineBehaviour*> (&engine.getEngineBehaviour());
    return behaviour != nullptr ? &behaviour->liveNotes : nullptr;
}

std::unique_ptr<tracktion::graph::Node> insertLiveNoteNode (tracktion::AudioTrack& track,
                                                            std::unique_ptr<tracktion::graph::Node> node,
                                                            std::function<bool()> trackPlays)
{
    auto* inputs = liveNoteInputs (track.edit.engine);
    auto* instrument = model::findInstrument (track);
    if (inputs == nullptr || instrument == nullptr)
        return node;
    return audio::makeLiveNoteNode (std::move (node), inputs->inputFor (track.edit, track.itemID), instrument,
                                    std::move (trackPlays));
}

audio::DeviceTaps* deviceTaps (tracktion::Engine& engine) noexcept
{
    auto* behaviour = dynamic_cast<VibeEngineBehaviour*> (&engine.getEngineBehaviour());
    return behaviour != nullptr ? &behaviour->taps : nullptr;
}

std::shared_ptr<audio::SignalTap> masterSignalTap (tracktion::Engine& engine) noexcept
{
    const auto* behaviour = dynamic_cast<const VibeEngineBehaviour*> (&engine.getEngineBehaviour());
    return behaviour != nullptr ? behaviour->masterTap : nullptr;
}

std::shared_ptr<audio::SignalTap> deviceSignalTap (tracktion::Plugin& plugin)
{
    auto* taps = deviceTaps (plugin.edit.engine);
    if (taps == nullptr || !model::isDevice (plugin))
        return nullptr;
    return taps->tapFor (plugin.edit, plugin.itemID);
}

std::unique_ptr<tracktion::graph::Node> tapUnprocessedDevice (tracktion::Plugin& plugin,
                                                              std::unique_ptr<tracktion::graph::Node> node)
{
    return audio::makeSignalTapNode (std::move (node), deviceSignalTap (plugin));
}

audio::MidiControllers* midiControllers (tracktion::Engine& engine) noexcept
{
    auto* behaviour = dynamic_cast<VibeEngineBehaviour*> (&engine.getEngineBehaviour());
    return behaviour != nullptr ? behaviour->controllers : nullptr;
}

std::shared_ptr<audio::PlaybackBrake> playbackBrake (tracktion::Engine& engine) noexcept
{
    const auto* behaviour = dynamic_cast<const VibeEngineBehaviour*> (&engine.getEngineBehaviour());
    return behaviour != nullptr ? behaviour->brake : nullptr;
}

bool shouldBrakePlayHead (tracktion::Engine& engine, bool playHeadRuns) noexcept
{
    auto* behaviour = dynamic_cast<VibeEngineBehaviour*> (&engine.getEngineBehaviour());
    return behaviour != nullptr && behaviour->brake->shouldStop (playHeadRuns);
}

bool isPlayHeadBraked (tracktion::Engine& engine) noexcept
{
    const auto* behaviour = dynamic_cast<const VibeEngineBehaviour*> (&engine.getEngineBehaviour());
    return behaviour != nullptr && behaviour->brake->isEngaged();
}

const char* defaultSystemAudioDeviceType() noexcept
{
#if JUCE_WINDOWS
    return "Windows Audio"; // WASAPI shared mode
#elif JUCE_MAC
    return "CoreAudio";
#else
    return "ALSA";
#endif
}

EngineHost::EngineHost (EngineHostOptions options)
    : headless (options.audioDevice != AudioDeviceMode::system)
{
    JUCE_ASSERT_MESSAGE_THREAD

    auto behaviour = std::make_unique<VibeEngineBehaviour> (!headless);
    auto masterMeter = behaviour->masterMeter;
    const std::weak_ptr<audio::SignalTap> masterTap = behaviour->masterTap; // T-127; weak: the hook outlives the host
    // T-044: the desktop app's UIBehaviour shows plugin editor windows; headless engines use Tracktion's default.
    std::unique_ptr<tracktion::UIBehaviour> uiBehaviour;
    if (options.pluginEditorHost)
        uiBehaviour = options.pluginEditorHost();
    if (uiBehaviour == nullptr)
        uiBehaviour = std::make_unique<tracktion::UIBehaviour>();
    trackEngine = std::make_unique<tracktion::Engine> (
        std::make_unique<VibePropertyStorage> (juce::String (options.applicationName), options.settingsDirectory),
        std::move (uiBehaviour), std::move (behaviour));

    stretchedAudio = std::make_unique<model::StretchedAudioCache> (*trackEngine); // T-132
    deleter = std::make_unique<FolderDeleter>();                                  // T-215
    model::deleteAbandonedJoinFilesOfUnsavedProjects();                           // T-121
    if (auto* ownBehaviour = dynamic_cast<VibeEngineBehaviour*> (&trackEngine->getEngineBehaviour()))
    {
        ownBehaviour->stretchedAudio = stretchedAudio.get();
        ownBehaviour->deleter = deleter.get();
    }

    // T-112: Tracktion skips whole audio blocks while JUCE's measured CPU load of the audio callback is above its
    // mute limit (0.98): no output, no input given to the inputs (recordings lose that block, so a take jumps in its
    // input), and its stream time stands still. The load is a filtered proportion of the block period (JUCE
    // AudioProcessLoadMeasurer, 0.2 per block), so one block the OS preempts for a few periods keeps it above the
    // limit for several blocks. Headless audio threads are not real-time (ADR-113) and get preempted on loaded
    // machines (most likely why a macOS CI take of the T-073 rebuild test did not match its input). Their output is
    // discarded, so there is nothing to protect: never mute. The load is clamped to [0, 1], so a limit above 1 is
    // never reached. The desktop app with system devices keeps Tracktion's protection.
    if (headless)
        trackEngine->getDeviceManager().setCpuLimitBeforeMuting (2.0);

    // T-050 master meter: Tracktion appends this stage to each output device's mix (after the master plugins,
    // master volume and master fades) in live playback graphs; offline renders do not use it. The hook is a
    // process-wide static, so with several EngineHosts alive the newest one's meter sees every engine's output.
    // The node keeps the meter alive (shared_ptr) for as long as a graph uses it. The tap (T-127) stands at the same
    // place.
    tracktion::EditNodeBuilder::insertOptionalLastStageNode =
        [masterMeter, masterTap] (std::unique_ptr<tracktion::graph::Node> node)
    { return audio::makeSignalTapNode (audio::makeLevelMeterNode (std::move (node), masterMeter), masterTap.lock()); };

    // Vibe's own built-in devices (T-017), so Edits can create and load them like Tracktion's internal plugins.
    trackEngine->getPluginManager().createBuiltInType<audio::BuiltinSynthPlugin>();
    trackEngine->getPluginManager().createBuiltInType<audio::TrackFaderPlugin>();       // T-047 track fader
    trackEngine->getPluginManager().createBuiltInType<audio::BuiltinSamplerPlugin>();   // T-045 sampler
    trackEngine->getPluginManager().createBuiltInType<audio::BuiltinDrumSynthPlugin>(); // T-144
    trackEngine->getPluginManager().createBuiltInType<audio::InstrumentRackPlugin>();   // T-137
    audio::registerBuiltinEffects (trackEngine->getPluginManager());                    // T-046 built-in effects

    // T-072: Tracktion persists its engine-wide record count-in mode; only ScopedCountIn sets it (model/Metronome.h).
    // Clears what a run that crashed during a record() may have left.
    model::resetCountIn (*trackEngine);

    // T-069: the virtual test MIDI input lives in Tracktion's persisted list of virtual MIDI devices; it exists only
    // in AudioDeviceMode::test (also removes a leftover of a test-device run that crashed).
    // T-070: a test-device engine keeps the input's device settings (enabled) of the previous test-device run.
    audio::setTestMidiInputRegistered (*trackEngine, false, options.audioDevice == AudioDeviceMode::test);
    audio::setTestMidiPortsRegistered (*trackEngine, {}); // T-190
    // T-069 review: a test-device run also persists its "Vibe Test" device setup; without test devices that stored
    // setup is ignored (removed before DeviceManager::initialise), so the engine starts from its normal device.
    if (options.audioDevice != AudioDeviceMode::test)
        audio::discardStoredTestDeviceSetup (*trackEngine);

    if (options.audioDevice == AudioDeviceMode::nullRealtime)
    {
        initialiseDeviceManager();
        if (!openStoredDevice ({audio::nullDeviceTypeName}))
            openNullDevice (options.sampleRate, options.bufferSize);
    }
    else if (options.audioDevice == AudioDeviceMode::test)
    {
        auto input = audio::TestAudioInput::silent();
        if (options.testAudioInputFile != juce::File())
            input = audio::TestAudioInput::load (options.testAudioInputFile, deviceError);

        if (input != nullptr)
        {
            juce::StringArray midiPorts;
            for (const auto& name : options.testMidiPorts)
                midiPorts.add (juce::String::fromUTF8 (name.c_str()));
            testDeviceSet = std::make_unique<audio::TestDevices> (*trackEngine, std::move (input), midiPorts);
            testDeviceSet->setSimulatedLatency (options.testInputLatencySamples, options.testOutputLatencySamples);
            testDeviceSet->setSimulatedWakeGranularity (options.testDeviceWakeGranularityMicroseconds);
            // Before initialise(): its MIDI scan creates the virtual MIDI device from the settings.
            audio::setTestMidiInputRegistered (*trackEngine, true);
            audio::setTestMidiPortsRegistered (*trackEngine, midiPorts);
            initialiseDeviceManager();
            testDeviceSet->attach (trackEngine->getDeviceManager()); // after Tracktion's own callback
            if (!openStoredDevice ({audio::testDeviceTypeName, audio::nullDeviceTypeName}))
                openRealtimeDevice (audio::testDeviceTypeName, audio::testDeviceName, audio::testInputChannels,
                                    options.sampleRate, options.bufferSize, AudioDeviceMode::test);
        }
    }
    else if (options.audioDevice == AudioDeviceMode::system)
    {
        openSystemDevice (options);
    }
}

void EngineHost::initialiseDeviceManager()
{
    auto& trackDeviceManager = trackEngine->getDeviceManager();
    auto& audioDeviceManager = trackDeviceManager.deviceManager;

    // Let the AudioDeviceManager create the system types first (none unless AudioDeviceMode::system), so ours is
    // added to the list instead of suppressing them.
    audioDeviceManager.getAvailableDeviceTypes();
    audioDeviceManager.addAudioDeviceType (std::make_unique<audio::NullRealtimeAudioIODeviceType>());
    if (testDeviceSet != nullptr)
        audioDeviceManager.addAudioDeviceType (
            std::make_unique<audio::NullRealtimeAudioIODeviceType> (testDeviceSet->deviceOptions()));

    prepareMidiDeviceSettings (*trackEngine); // T-110: before initialise() creates Tracktion's MIDI devices
    controllers = std::make_unique<audio::MidiControllers> (
        *trackEngine, testDeviceSet != nullptr ? &testDeviceSet->midiInput() : nullptr); // T-190: likewise

    // No inputs except the test device's (T-069), stereo output. Opens the stored (or a default) device; the caller
    // then selects the device explicitly, so stored device settings never decide which device is used.
    trackDeviceManager.initialise (testDeviceSet != nullptr ? audio::testInputChannels : 0, 2);

    // Build Tracktion's MIDI device list now instead of at the first periodic MIDI check. initialise() asks for a
    // rescan in 5 ms but then restarts its MIDI check timer with the 4 s scan interval, so the first full MIDI
    // device update (which rebuilds every playback context, stopping playback, and then once more because it
    // picks the default MIDI input) used to run whenever something next asked for a rescan. Every new
    // tracktion::AudioTrack asks for one (it disables its own track MIDI input device), so the first
    // track.create while playing stopped the transport twice (PlaybackController restarted it; ~30 ms gaps on
    // Linux, ~200 ms on Windows CI). Re-arming the 5 ms rescan here lets the update settle during the first
    // message-loop iterations after start-up, before anything can play; later rescans that find the same devices
    // return early and leave playback alone. With prepareMidiDeviceSettings() it is one update (T-110).
    trackDeviceManager.rescanMidiDeviceList();

    // T-070: device selection commands work on the device manager initialised here.
    deviceSelection = std::make_unique<audio::AudioDeviceSettings> (*trackEngine, testDeviceSet != nullptr);
    if (auto* behaviour = dynamic_cast<VibeEngineBehaviour*> (&trackEngine->getEngineBehaviour()))
    {
        behaviour->deviceSettings = deviceSelection.get();
        behaviour->controllers = controllers.get();
    }
}

bool EngineHost::openStoredDevice (const juce::StringArray& acceptedTypes)
{
    const auto stored = deviceSelection != nullptr ? deviceSelection->stored() : std::nullopt;
    if (!stored || (!acceptedTypes.isEmpty() && !acceptedTypes.contains (stored->type)))
        return false;

    if (const auto error = deviceSelection->open (*stored); !error.empty())
    {
        // Fall back to the mode's default device; the stored choice stays for a later start (device unplugged).
        storedDeviceError = "the stored audio device '" + stored->outputDevice.toStdString() + "' (" +
                            stored->type.toStdString() + ") did not open: " + error;
        trackEngine->getDeviceManager().deviceManager.closeAudioDevice();
        return false;
    }

    deviceError.clear();
    if (stored->type == audio::nullDeviceTypeName)
        deviceMode = AudioDeviceMode::nullRealtime;
    else if (stored->type == audio::testDeviceTypeName)
        deviceMode = AudioDeviceMode::test;
    else
        deviceMode = AudioDeviceMode::system;
    return true;
}

void EngineHost::openNullDevice (double sampleRate, int bufferSize)
{
    openRealtimeDevice (audio::nullDeviceTypeName, audio::nullDeviceName, 0, sampleRate, bufferSize,
                        AudioDeviceMode::nullRealtime);
}

void EngineHost::openRealtimeDevice (const char* typeName, const char* deviceName, int numInputs, double sampleRate,
                                     int bufferSize, AudioDeviceMode mode)
{
    auto& audioDeviceManager = trackEngine->getDeviceManager().deviceManager;

    // DeviceManager::initialise opened the stored (or a default) device; close it before switching types, so JUCE
    // does not sleep 1.5 s on the message thread (see openDefaultSystemOutput).
    if (audioDeviceManager.getCurrentAudioDeviceType() != typeName)
        audioDeviceManager.closeAudioDevice();
    audioDeviceManager.setCurrentAudioDeviceType (typeName, true);

    juce::AudioDeviceManager::AudioDeviceSetup setup;
    setup.outputDeviceName = deviceName;
    setup.inputDeviceName = numInputs > 0 ? juce::String (deviceName) : juce::String();
    setup.sampleRate = sampleRate;
    setup.bufferSize = bufferSize;
    setup.useDefaultInputChannels = false;
    setup.inputChannels.clear();
    if (numInputs > 0)
        setup.inputChannels.setRange (0, numInputs, true);
    setup.useDefaultOutputChannels = false;
    setup.outputChannels.clear();
    setup.outputChannels.setRange (0, 2, true);

    const auto error = audioDeviceManager.setAudioDeviceSetup (setup, true);
    deviceError = error.toStdString();

    if (auto* device = nullAudioDevice(); deviceError.empty())
    {
        if (device == nullptr || device->getTypeName() != typeName)
            deviceError = "the " + std::string (typeName) + " audio device did not open";
        else if (device->getActiveInputChannels().countNumberOfSetBits() != numInputs)
            deviceError = "the " + std::string (typeName) + " audio device opened without its inputs";
        else if (std::abs (device->getCurrentSampleRate() - sampleRate) > 1.0e-6 ||
                 device->getCurrentBufferSizeSamples() != bufferSize)
            deviceError = "unsupported null device setup " + std::to_string (sampleRate) + " Hz / " +
                          std::to_string (bufferSize) + " samples";
    }

    if (deviceError.empty())
    {
        deviceMode = mode;
    }
    else
    {
        // Do not leave a device running with a setup the caller did not ask for (T-090 review minor).
        audioDeviceManager.closeAudioDevice();
        deviceMode = AudioDeviceMode::none;
    }
}

void EngineHost::openSystemDevice (const EngineHostOptions& options)
{
    initialiseDeviceManager();
    if (openStoredDevice ({}))
        return;

    const auto typeName = options.systemDeviceType.empty() ? juce::String (defaultSystemAudioDeviceType())
                                                           : juce::String (options.systemDeviceType);

    fallbackReason = openDefaultSystemOutput (typeName);
    if (fallbackReason.empty())
    {
        deviceMode = AudioDeviceMode::system;
        return;
    }

    trackEngine->getDeviceManager().deviceManager.closeAudioDevice();
    openNullDevice (options.sampleRate, options.bufferSize);
}

std::string EngineHost::openDefaultSystemOutput (const juce::String& typeName)
{
    auto& audioDeviceManager = trackEngine->getDeviceManager().deviceManager;

    juce::AudioIODeviceType* type = nullptr;
    for (auto* candidate : audioDeviceManager.getAvailableDeviceTypes())
        if (candidate->getTypeName() == typeName && typeName != audio::nullDeviceTypeName)
            type = candidate;

    if (type == nullptr)
        return "audio device type '" + typeName.toStdString() + "' is not available";

    type->scanForDevices();
    const auto outputs = type->getDeviceNames (false);
    if (outputs.isEmpty())
        return "no " + typeName.toStdString() + " output device found";

    const auto defaultIndex = type->getDefaultDeviceIndex (false);
    const auto outputName = outputs[juce::isPositiveAndBelow (defaultIndex, outputs.size()) ? defaultIndex : 0];

    // DeviceManager::initialise opened the stored device (e.g. "Vibe Null" after an earlier fallback). Close it
    // first: switching types with a device open makes JUCE sleep 1.5 s on the message thread (T-091 review).
    audioDeviceManager.closeAudioDevice();
    audioDeviceManager.setCurrentAudioDeviceType (typeName, true);

    juce::AudioDeviceManager::AudioDeviceSetup setup;
    setup.outputDeviceName = outputName;
    setup.inputDeviceName = {};
    setup.sampleRate = 0.0; // the device's default
    setup.bufferSize = 0;   // the device's default
    setup.useDefaultInputChannels = false;
    setup.inputChannels.clear();
    setup.useDefaultOutputChannels = true; // the first two outputs (DeviceManager::initialise (0, 2))

    const auto description = "'" + outputName.toStdString() + "' (" + typeName.toStdString() + ")";
    if (const auto error = audioDeviceManager.setAudioDeviceSetup (setup, true); error.isNotEmpty())
        return "cannot open " + description + ": " + error.toStdString();

    auto* device = audioDeviceManager.getCurrentAudioDevice();
    if (device == nullptr || !device->isOpen() || audio::asNullRealtimeDevice (device) != nullptr)
        return description + " did not open";
    if (device->getActiveOutputChannels().isZero())
        return description + " opened without output channels";

    return {};
}

audio::NullRealtimeAudioIODevice* EngineHost::nullAudioDevice() noexcept
{
    return audio::asNullRealtimeDevice (trackEngine->getDeviceManager().deviceManager.getCurrentAudioDevice());
}

int EngineHost::stopBackgroundJobThreads (int timeoutMilliseconds)
{
    JUCE_ASSERT_MESSAGE_THREAD

    // Once stopped, the threads are gone: the stop jobs below would never run.
    if (std::exchange (backgroundJobThreadsStopped, true))
        return 0;

    auto& backgroundJobs = trackEngine->getBackgroundJobs();
    // The first thing tracktion::Engine's destructor does with the pool too (it waits up to 35 s).
    backgroundJobs.stopAndDeleteAllRunningJobs();

    auto& pool = backgroundJobs.getPool();
    const auto numThreads = static_cast<std::size_t> (pool.getNumThreads());

    struct StoppedThreads
    {
        std::mutex mutex;
        std::condition_variable allStopped;
        std::vector<juce::Thread*> threads;
    };
    const auto stopped = std::make_shared<StoppedThreads>();

    // A pool thread checks threadShouldExit() after every job and leaves its loop when it is set, so each pool
    // thread runs exactly one of these jobs and then exits: numThreads jobs stop every thread.
    for (std::size_t i = 0; i < numThreads; ++i)
    {
        pool.addJob (
            [stopped]
            {
                auto* thread = juce::Thread::getCurrentThread();
                thread->signalThreadShouldExit();

                const std::scoped_lock lock (stopped->mutex);
                stopped->threads.push_back (thread);
                stopped->allStopped.notify_all();
            });
    }

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds (timeoutMilliseconds);
    std::vector<juce::Thread*> threads;
    {
        std::unique_lock lock (stopped->mutex);
        stopped->allStopped.wait_until (lock, deadline, [&] { return stopped->threads.size() == numThreads; });
        threads = stopped->threads;
    }

    if (threads.size() != numThreads)
        pool.removeAllJobs (true, 0); // Drop the stop jobs no thread took; the engine's destructor takes over.

    // The juce::Thread objects live as long as the pool. A thread is "running" until it has left run() and
    // released its handle; waiting here is what the pool's destructor would only do for 500 ms.
    for (auto* thread : threads)
    {
        const auto remaining =
            std::chrono::duration_cast<std::chrono::milliseconds> (deadline - std::chrono::steady_clock::now()).count();
        thread->waitForThreadToExit (static_cast<int> (std::max<std::int64_t> (remaining, 0)));
    }

    return static_cast<int> (threads.size());
}

bool EngineHost::stopThumbnailCacheThread (int timeoutMilliseconds)
{
    JUCE_ASSERT_MESSAGE_THREAD

    // juce::AudioThumbnailCache starts this thread in its constructor and never restarts it.
    return stopTimeSliceThread (trackEngine->getAudioFileManager().getAudioThumbnailCache().getTimeSliceThread(),
                                timeoutMilliseconds);
}

juce::TimeSliceThread& EngineHost::previewBufferThread() noexcept
{
    return trackEngine->getAudioFileManager().cache.*memberPointer (PreviewBufferThreadTag{});
}

juce::TimeSliceThread& EngineHost::audioFileDecompressingThread()
{
    JUCE_ASSERT_MESSAGE_THREAD
    return trackEngine->getBufferedAudioFileManager().*memberPointer (DecompressingThreadTag{});
}

bool EngineHost::stopAudioFileReaderThreads (int timeoutMilliseconds)
{
    JUCE_ASSERT_MESSAGE_THREAD

    // One deadline for both: the second thread may have been busy (and so exits) while waiting for the first.
    const auto deadline = juce::Time::getMillisecondCounterHiRes() + timeoutMilliseconds;
    const auto remaining = [deadline]
    { return static_cast<int> (std::max (0.0, deadline - juce::Time::getMillisecondCounterHiRes())); };

    const bool previewStopped = stopTimeSliceThread (previewBufferThread(), timeoutMilliseconds);
    const bool decompressingStopped = stopTimeSliceThread (audioFileDecompressingThread(), remaining());
    return previewStopped && decompressingStopped;
}

EngineHost::~EngineHost()
{
    JUCE_ASSERT_MESSAGE_THREAD
    // Stop the engine's threads that Tracktion/JUCE would otherwise stop with a short timeout and kill (T-017,
    // T-097, T-098). The audio device thread and Tracktion's own threads with long timeouts
    // (CacheMapper/CacheRefresher: 15 s) are left to the engine's destructor.
    stopBackgroundJobThreads();
    stopThumbnailCacheThread();
    stopAudioFileReaderThreads();
    if (auto* behaviour = dynamic_cast<VibeEngineBehaviour*> (&trackEngine->getEngineBehaviour()))
        behaviour->controllers = nullptr;
    controllers.reset(); // before the test ports and Tracktion's MIDI devices it uses
    if (testDeviceSet != nullptr)
    {
        // T-069: the virtual MIDI input must not outlive this run in the settings. Close the device first, so the
        // stream clock stops and the MIDI delivery thread has nothing left to deliver.
        trackEngine->getDeviceManager().deviceManager.closeAudioDevice();
        testDeviceSet->detach();
        // T-070: its device settings (enabled) stay for the next test-device run.
        audio::setTestMidiInputRegistered (*trackEngine, false, true);
        audio::setTestMidiPortsRegistered (*trackEngine, {});
        testDeviceSet.reset();
    }
    if (auto* behaviour = dynamic_cast<VibeEngineBehaviour*> (&trackEngine->getEngineBehaviour()))
    {
        behaviour->deviceSettings = nullptr;
        behaviour->stretchedAudio = nullptr;
        behaviour->deleter = nullptr;
    }
    deviceSelection.reset();
    stretchedAudio.reset(); // T-132; every Edit is gone, so no graph reads its files
    trackEngine.reset();
}
} // namespace vibe
