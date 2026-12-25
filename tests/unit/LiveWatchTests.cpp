// T-127: live data of devices and tracks for the graphical panels (live.watch, live.unwatch, live.data).
// AC1: an EQ with a 1 kHz tone: spectrum peak within one bin of 1 kHz in front of and behind it, the EQ gain between
//      them (real-time null device).
// AC2: the compressor's gain reduction is that of its static curve within 1 dB.
// AC3: no allocation on the audio thread; no samples copied and nothing sent without a watch. Over a connection (only
//      the watching client gets messages, their rate, disconnect, live.ended): RpcServerTests.cpp ("T-127 ...").
//      A client that does not read: tests/rpc/test_live_data.py.
// live.getData: the same data for agents, measured once.
// Also: the spectrum itself; bypass, latency, VST3 devices, groups and the master; silence; several clients; the end of
// watches when the device, track or project goes away.

#include "support/AllocationCounter.h"
#include "support/AudioFixtures.h"
#include "support/TestEngine.h"
#include "vibe/EngineHost.h"
#include "vibe/analysis/LiveSpectrum.h"
#include "vibe/audio/BuiltinEffects.h"
#include "vibe/audio/SignalTap.h"
#include "vibe/audio/TrackFader.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/Devices.h"
#include "vibe/model/LiveWatches.h"
#include "vibe/model/Mixer.h"
#include "vibe/model/Project.h"
#include "vibe/model/Tracks.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

using Catch::Approx;
using nlohmann::json;
using vibe::analysis::LiveSpectrum;
using vibe::audio::SignalTap;
using vibe::commands::CommandDispatcher;
using vibe::commands::ErrorCode;
using vibe::model::LiveWatches;
using vibe::test::pumpMessageLoop;

namespace
{
using Clock = std::chrono::steady_clock;
constexpr double floorDb = LiveSpectrum::floorDb;

std::vector<float> sine (double frequency, std::size_t samples, double rate = 48000.0, float amplitude = 1.0f)
{
    std::vector<float> result (samples);
    for (std::size_t i = 0; i < samples; ++i)
        result[i] = amplitude * static_cast<float> (std::sin (juce::MathConstants<double>::twoPi * frequency *
                                                              static_cast<double> (i) / rate));
    return result;
}

std::size_t peakBin (const std::vector<double>& spectrum)
{
    REQUIRE (spectrum.size() == static_cast<std::size_t> (LiveSpectrum::numBins));
    return static_cast<std::size_t> (
        std::distance (spectrum.begin(), std::max_element (spectrum.begin(), spectrum.end())));
}

/** The bin whose centre is nearest to `frequency` on the logarithmic axis. */
std::size_t binOf (double frequency)
{
    const auto frequencies = LiveSpectrum::frequencies();
    std::size_t best = 0;
    for (std::size_t i = 0; i < frequencies.size(); ++i)
        if (std::abs (std::log (frequencies[i] / frequency)) < std::abs (std::log (frequencies[best] / frequency)))
            best = i;
    return best;
}

bool withinOneBin (std::size_t bin, double frequency)
{
    const auto expected = binOf (frequency);
    return bin + 1 >= expected && bin <= expected + 1;
}

bool allAtFloor (const vibe::schema::LiveSignal& signal)
{
    return signal.peakDb <= floorDb && signal.spectrum.size() == static_cast<std::size_t> (LiveSpectrum::numBins) &&
           std::all_of (signal.spectrum.begin(), signal.spectrum.end(), [] (double db) { return db <= floorDb; });
}

struct Fixture
{
    explicit Fixture (vibe::AudioDeviceMode mode = vibe::AudioDeviceMode::none)
        : testEngine (mode)
        , dispatcher (testEngine.engine())
    {
        call ("project.new");
        pumpMessageLoop (100);
    }

    json call (const std::string& method, const json& params = json::object(), std::uint64_t client = 0)
    {
        dispatcher.context().setCaller (client);
        const auto result = dispatcher.dispatch (method, params);
        dispatcher.context().setCaller (0);
        INFO (method << " " << params.dump() << " -> " << result.toJson().dump());
        REQUIRE (result.ok());
        return result.value();
    }

    ErrorCode errorOf (const std::string& method, const json& params)
    {
        const auto result = dispatcher.dispatch (method, params);
        INFO (method << " " << params.dump() << " -> " << result.toJson().dump());
        REQUIRE_FALSE (result.ok());
        return result.error().code;
    }

    std::string track (const std::string& kind = "audio")
    {
        return call ("track.create", {{"kind", kind}}).at ("track").at ("id").get<std::string>();
    }

    std::string effect (const std::string& trackId, const std::string& pluginId)
    {
        return call ("device.addEffect", {{"trackId", trackId}, {"pluginId", pluginId}})
            .at ("device")
            .at ("id")
            .get<std::string>();
    }

    void set (const std::string& device, const std::string& parameter, double value)
    {
        call ("device.setParameter", {{"deviceId", device}, {"parameterId", parameter}, {"value", value}});
    }

    /** A stereo tone of 20 s from beat 0. */
    void tone (const std::string& trackId, double frequency, float amplitude = 0.5f)
    {
        const auto file = testEngine.tempDir().file ("tone" + juce::String (frequency) + ".wav");
        REQUIRE (
            vibe::test::writeWav (file, vibe::test::sineBuffer (20.0, frequency, 48000.0, 2, amplitude), 48000.0, 24));
        call ("clip.importAudio",
              {{"trackId", trackId}, {"filePath", file.getFullPathName().toStdString()}, {"start", 0}});
    }

    vibe::model::Project& project() { return *dispatcher.context().project(); }
    LiveWatches& watches() { return project().liveWatches(); }

    std::shared_ptr<SignalTap> tapOf (const std::string& deviceId)
    {
        return vibe::deviceTaps (testEngine.engine())
            ->tapFor (project().edit(), tracktion::EditItemID::fromString (juce::String (deviceId)));
    }

    /** One update; keeps the latest data per target and counts the messages per client. */
    void update (Clock::time_point now = Clock::now())
    {
        watches().update (now,
                          [this] (const vibe::schema::LiveDataParams& data, const std::vector<LiveWatches::Owner>& to)
                          {
                              latest[data.deviceId ? *data.deviceId : *data.trackId] = data;
                              std::vector<LiveWatches::Owner> missed;
                              for (const auto client : to)
                              {
                                  if (slowClient == client)
                                      missed.push_back (client);
                                  else
                                      ++messages[client];
                              }
                              return missed;
                          });
    }

    /** Runs the message loop and updates 30 times per second until the condition holds. */
    bool updateUntil (const std::function<bool()>& condition, double seconds = 8.0)
    {
        const auto deadline = Clock::now() + std::chrono::duration<double> (seconds);
        while (!condition())
        {
            if (Clock::now() > deadline)
                return false;
            pumpMessageLoop (33);
            update();
        }
        return true;
    }

    void updateFor (double seconds)
    {
        updateUntil ([] { return false; }, seconds);
    }

    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher;
    std::map<std::string, vibe::schema::LiveDataParams> latest;
    std::map<LiveWatches::Owner, int> messages;
    std::optional<LiveWatches::Owner> slowClient;
};

/** Sends stereo blocks through both sides of a device's tap, as the audio thread does. */
void feed (SignalTap& tap, const std::vector<float>& input, const std::vector<float>& output, double rate = 48000.0,
           int blockSize = 256)
{
    REQUIRE (input.size() == output.size());
    for (std::size_t start = 0; start < input.size(); start += static_cast<std::size_t> (blockSize))
    {
        const auto count = static_cast<int> (std::min (input.size() - start, static_cast<std::size_t> (blockSize)));
        tap.captureInput (input.data() + start, input.data() + start, count);
        tap.captureOutput (output.data() + start, output.data() + start, count, rate);
    }
}
} // namespace

TEST_CASE ("T-127 the live spectrum shows a sine at its frequency and level", "[live][analysis]")
{
    const auto frequencies = LiveSpectrum::frequencies();
    REQUIRE (frequencies.size() == static_cast<std::size_t> (LiveSpectrum::numBins));
    CHECK (frequencies.front() == Approx (20.0));
    CHECK (frequencies.back() == Approx (20000.0));

    for (const auto rate : {44100.0, 48000.0, 96000.0})
    {
        LiveSpectrum spectrum (rate);
        const auto size = static_cast<std::size_t> (spectrum.fftSize());
        for (const auto frequency : {30.0, 55.0, 100.0, 440.0, 1000.0, 5000.0, 15000.0, 19500.0})
        {
            INFO (rate << " Hz, tone " << frequency);
            const auto tone = sine (frequency, size, rate, 0.5f);
            const auto levels = spectrum.measure (tone, tone);
            CHECK (withinOneBin (peakBin (levels), frequency));
            const auto peak = *std::max_element (levels.begin(), levels.end());
            CHECK (peak <= -5.6);
            CHECK (peak >= -6.02 - 1.6);
        }
    }

    LiveSpectrum spectrum (48000.0);
    const auto size = static_cast<std::size_t> (spectrum.fftSize());
    const auto tone = sine (1000.0, size);
    auto inverted = tone;
    for (auto& sample : inverted)
        sample = -sample;
    const auto both = spectrum.measure (tone, tone);
    const auto opposite = spectrum.measure (tone, inverted);
    CHECK (opposite[peakBin (opposite)] == Approx (both[peakBin (both)]).margin (0.01));
    const std::vector<float> nothing (size, 0.0f);
    const auto leftOnly = spectrum.measure (tone, nothing);
    CHECK (leftOnly[peakBin (leftOnly)] == Approx (both[peakBin (both)] - 3.01).margin (0.01));
    const auto silent = spectrum.measure (nothing, nothing);
    CHECK (std::all_of (silent.begin(), silent.end(), [] (double db) { return db <= floorDb; }));

    auto broken = tone;
    broken[5] = std::numeric_limits<float>::quiet_NaN();
    broken[6] = std::numeric_limits<float>::infinity();
    const auto repaired = spectrum.measure (broken, broken);
    CHECK (std::all_of (repaired.begin(), repaired.end(), [] (double db) { return std::isfinite (db); }));

    // Above the Nyquist frequency of a low sample rate there is nothing.
    LiveSpectrum low (22050.0);
    const auto lowTone = sine (1000.0, static_cast<std::size_t> (low.fftSize()), 22050.0);
    const auto lowLevels = low.measure (lowTone, lowTone);
    CHECK (withinOneBin (peakBin (lowLevels), 1000.0));
    CHECK (lowLevels.back() <= floorDb);
}

TEST_CASE ("T-127 AC1 watching an EQ reports a 1 kHz tone in front of and behind it with the EQ gain between them",
           "[live][realtime]")
{
    Fixture f (vibe::AudioDeviceMode::nullRealtime);
    const auto track = f.track();
    f.tone (track, 1000.0, 0.25f);
    const auto eq = f.effect (track, "eq");
    f.set (eq, "mid1Freq", 1000.0);
    f.set (eq, "mid1Gain", 6.0);

    const auto frequencies = f.call ("live.watch", {{"deviceId", eq}}).at ("frequencies").get<std::vector<double>>();
    CHECK (frequencies == LiveSpectrum::frequencies());
    f.call ("live.watch", {{"trackId", track}});
    f.call ("live.watch", {{"trackId", "master"}});

    f.call ("transport.play");
    // The window is full 0.17 s after the start.
    REQUIRE (f.updateUntil ([&] { return f.latest[eq].output.peakDb > -20.0; }));
    f.updateFor (0.5);

    const auto data = f.latest[eq];
    REQUIRE (data.input.has_value());
    const auto in = peakBin (data.input->spectrum);
    const auto out = peakBin (data.output.spectrum);
    INFO ("in " << frequencies[in] << " Hz " << data.input->spectrum[in] << " dB, out " << frequencies[out] << " Hz "
                << data.output.spectrum[out] << " dB");
    CHECK (withinOneBin (in, 1000.0));
    CHECK (withinOneBin (out, 1000.0));
    CHECK (data.input->spectrum[in] == Approx (-12.04).margin (1.6));
    CHECK (data.output.spectrum[out] - data.input->spectrum[in] == Approx (6.0).margin (0.3));
    CHECK (data.input->peakDb == Approx (-12.04).margin (0.2));
    CHECK (data.output.peakDb == Approx (-6.04).margin (0.3));
    CHECK_FALSE (data.gainReductionDb.has_value());
    CHECK_FALSE (data.trackId.has_value());

    // A track's signal is the one behind its fader.
    f.call ("mixer.setVolume", {{"trackId", track}, {"volumeDb", -10.0}});
    f.updateFor (0.5);
    for (const auto& target : {track, std::string ("master")})
    {
        INFO (target);
        const auto& mix = f.latest[target];
        CHECK_FALSE (mix.input.has_value());
        CHECK (mix.trackId == target);
        CHECK (withinOneBin (peakBin (mix.output.spectrum), 1000.0));
        CHECK (mix.output.peakDb == Approx (-16.04).margin (0.3));
    }

    // Bypassed: the output is the input. The graph and its taps survive the change.
    f.call ("device.setBypass", {{"deviceId", eq}, {"bypassed", true}});
    REQUIRE (f.updateUntil ([&] { return std::abs (f.latest[eq].output.peakDb - f.latest[eq].input->peakDb) < 0.05; }));
    f.updateFor (0.4);
    CHECK (f.latest[eq].output.spectrum == f.latest[eq].input->spectrum);
    CHECK (f.latest[eq].input->peakDb == Approx (-12.04).margin (0.2));

    // Muted: the track is silent.
    f.call ("track.setMute", {{"trackId", track}, {"muted", true}});
    CHECK (f.updateUntil ([&] { return allAtFloor (f.latest[track].output); }));
}

TEST_CASE ("T-127 AC2 watching the compressor reports the gain reduction of its static curve", "[live][realtime]")
{
    Fixture f (vibe::AudioDeviceMode::nullRealtime);
    const auto track = f.track();
    f.tone (track, 1000.0, 0.5f); // -6.02 dBFS
    const auto compressor = f.effect (track, "compressor");
    f.set (compressor, "makeup", 6.0); // not part of the gain reduction
    f.call ("live.watch", {{"deviceId", compressor}});
    f.call ("transport.play");

    struct Setting
    {
        double threshold;
        double ratio;
    };
    for (const auto& setting : {Setting{-30.0, 4.0}, Setting{-18.0, 2.0}, Setting{-40.0, 20.0}, Setting{0.0, 10.0}})
    {
        f.set (compressor, "threshold", setting.threshold);
        f.set (compressor, "ratio", setting.ratio);
        const auto expected = std::max (0.0, -6.02 - setting.threshold) * (1.0 - 1.0 / setting.ratio);
        INFO ("threshold " << setting.threshold << ", ratio " << setting.ratio << ", expected " << expected);
        f.updateFor (1.2); // ten release times
        const auto& data = f.latest[compressor];
        REQUIRE (data.gainReductionDb.has_value());
        CHECK (*data.gainReductionDb == Approx (expected).margin (1.0));
        REQUIRE (data.input.has_value());
        CHECK (data.output.peakDb - data.input->peakDb == Approx (6.0 - expected).margin (1.0));
    }

    // An agent sees the same without a watch.
    f.set (compressor, "threshold", -30.0);
    f.updateFor (1.2);
    f.call ("live.unwatch", {{"deviceId", compressor}});
    const auto once = f.call ("live.getData", {{"deviceId", compressor}});
    CHECK (once.at ("gainReductionDb").get<double>() == Approx (23.98 * 0.9).margin (1.0)); // ratio 10
    f.call ("live.watch", {{"deviceId", compressor}});
    REQUIRE (f.updateUntil ([&] { return f.latest[compressor].gainReductionDb.value_or (0.0) > 10.0; }));
    SECTION ("bypassed: none")
    {
        f.call ("device.setBypass", {{"deviceId", compressor}, {"bypassed", true}});
        CHECK (f.updateUntil ([&] { return f.latest[compressor].gainReductionDb == 0.0; }));
        CHECK (f.latest[compressor].output.peakDb > -7.0);
    }
    SECTION ("after stop: silence once, then no messages until it plays again")
    {
        f.call ("transport.stop");
        // The compressor releases while silence runs through it.
        REQUIRE (f.updateUntil (
            [&] { return allAtFloor (f.latest[compressor].output) && f.latest[compressor].gainReductionDb == 0.0; }));
        f.updateFor (0.3);
        const auto sent = f.messages[0];
        f.updateFor (0.5);
        CHECK (f.messages[0] == sent);
        f.call ("transport.play");
        CHECK (f.updateUntil ([&] { return f.latest[compressor].gainReductionDb.value_or (0.0) > 10.0; }));
        CHECK (f.messages[0] > sent);
    }
}

TEST_CASE ("T-127 a VST3 device, a device on a group and an instrument can be watched", "[live][realtime][vst3]")
{
    Fixture f (vibe::AudioDeviceMode::nullRealtime);
    f.dispatcher.context().pluginScanner().workerExecutable = juce::File (juce::String::fromUTF8 (VIBE_ENGINE_EXE));
    f.call ("plugins.scan", {{"paths", {juce::String::fromUTF8 (VIBE_TEST_PLUGINS_DIR).toStdString()}}});
    std::string gainId;
    const auto list = f.call ("plugins.list");
    for (const auto& plugin : list.at ("plugins"))
        if (plugin.at ("name") == "VibeTestGain")
            gainId = plugin.at ("id").get<std::string>();
    REQUIRE_FALSE (gainId.empty());

    const auto track = f.track ("midi");
    const auto synth = f.call ("device.addInstrument", {{"trackId", track}}).at ("device").at ("id").get<std::string>();
    const auto hosted = f.effect (track, gainId);
    f.set (
        hosted,
        f.call ("device.listParameters", {{"deviceId", hosted}}).at ("parameters").at (0).at ("id").get<std::string>(),
        -6.0);
    const auto group = f.call ("track.group", {{"trackIds", {track}}}).at ("group").at ("id").get<std::string>();
    const auto filter = f.effect (group, "filter"); // low-pass at 1 kHz

    for (const auto& device : {synth, hosted, filter})
        f.call ("live.watch", {{"deviceId", device}});
    f.call ("live.watch", {{"trackId", group}});

    // Live notes with the transport stopped.
    f.call ("track.noteOn", {{"trackId", track}, {"pitch", 81}}); // 880 Hz
    REQUIRE (f.updateUntil ([&] { return f.latest[group].output.peakDb > -40.0; }));
    f.updateFor (0.5);
    CHECK (f.call ("transport.get").at ("playing") == false);

    CHECK_FALSE (f.latest[synth].input.has_value());
    const auto hasNote = [] (const std::vector<double>& spectrum)
    { return spectrum[binOf (880.0)] > spectrum[binOf (600.0)] + 20.0; };
    CHECK (hasNote (f.latest[synth].output.spectrum));
    REQUIRE (f.latest[hosted].input.has_value());
    CHECK (f.latest[hosted].output.peakDb - f.latest[hosted].input->peakDb == Approx (-6.0).margin (0.3));
    REQUIRE (f.latest[filter].input.has_value());
    const auto bin = binOf (880.0);
    CHECK (f.latest[filter].output.spectrum[bin] < f.latest[filter].input->spectrum[bin] - 1.0);
    CHECK (hasNote (f.latest[group].output.spectrum));

    f.call ("track.noteOff", {{"trackId", track}, {"pitch", 81}});
    CHECK (f.updateUntil ([&] { return allAtFloor (f.latest[synth].output); }));
}

TEST_CASE ("T-127 AC3 the audio thread does not allocate while a client watches", "[live]")
{
    Fixture f;
    constexpr int blockSize = 128;
    const auto tone = sine (1000.0, blockSize, 48000.0, 0.5f);

    SECTION ("the tap node, with MIDI")
    {
        /** A node with two channels of sound and a few MIDI messages. */
        class SourceNode final : public tracktion::graph::Node
        {
        public:
            tracktion::graph::NodeProperties getNodeProperties() override
            {
                tracktion::graph::NodeProperties props;
                props.hasAudio = props.hasMidi = true;
                props.numberOfChannels = 2;
                return props;
            }
            bool isReadyToProcess() override { return true; }
            void process (ProcessContext& pc) override
            {
                pc.buffers.midi.isAllNotesOff = true;
                for (int i = 0; i < 100; ++i)
                    pc.buffers.midi.addMidiMessage (juce::MidiMessage::controllerEvent (1, 1, i), 0.0, {});
                for (choc::buffer::ChannelCount ch = 0; ch < 2; ++ch)
                    for (choc::buffer::FrameCount i = 0; i < pc.buffers.audio.getNumFrames(); ++i)
                        pc.buffers.audio.getSample (ch, i) = 0.25f;
            }
        };

        const auto tap = std::make_shared<SignalTap> (SignalTap::Signals::inputAndOutput);
        auto sourceNode = std::make_unique<SourceNode>();
        tracktion::graph::Node& source = *sourceNode;
        const auto after = vibe::audio::makeSignalTapNode (std::move (sourceNode), tap);
        tracktion::graph::NodeGraph graph;
        const tracktion::graph::PlaybackInitialisationInfo info{48000.0, blockSize, graph};
        for (auto* node : {&source, after.get()})
            node->initialise (info);
        std::int64_t position = 0;
        const auto allocationsInBlock = [&]
        {
            const juce::Range<std::int64_t> range (position, position + blockSize);
            position += blockSize;
            for (auto* node : {&source, after.get()})
                node->prepareForNextBlock (range);
            source.process (blockSize, range);
            const vibe::test::ScopedAllocationCount count;
            after->process (blockSize, range);
            return count.count();
        };
        std::array<std::vector<float>, SignalTap::numChannels> samples;

        // Without a watch: nothing is captured.
        CHECK (allocationsInBlock() == 0);
        const auto* const storage = after->getProcessedOutput().midi.begin();
        CHECK (after->getProcessedOutput().midi.size() == 100);
        CHECK (after->getProcessedOutput().midi.isAllNotesOff);
        CHECK (tap->read (samples) == 0);

        tap->start();
        for (int i = 0; i < 4; ++i)
            CHECK (allocationsInBlock() == 0);
        CHECK (after->getProcessedOutput().midi.begin() == storage); // juce::Array uses malloc, which is not counted
        CHECK (tap->read (samples) == 4 * blockSize);
        for (const auto& channel : samples)
        {
            CHECK (channel.size() == 4 * blockSize);
            CHECK (std::all_of (channel.begin(), channel.end(), [] (float s) { return s > 0.24f && s < 0.26f; }));
        }

        // Nobody reads: the FIFO fills up, then blocks are dropped.
        for (int i = 0; i < 2 * SignalTap::capacityFrames / blockSize; ++i)
            CHECK (allocationsInBlock() == 0);
        const auto full = tap->read (samples);
        CHECK (full <= SignalTap::capacityFrames);
        CHECK (full >= SignalTap::capacityFrames - blockSize);

        tap->stop();
        CHECK (allocationsInBlock() == 0);
        CHECK (tap->read (samples) == 0);
    }

    SECTION ("the track fader and the compressor")
    {
        const auto trackId = f.track();
        const auto compressorId = f.effect (trackId, "compressor");
        f.call ("live.watch", {{"trackId", trackId}});
        f.call ("live.watch", {{"deviceId", compressorId}});
        auto* track = vibe::model::findTrack (f.project().edit(), trackId);
        REQUIRE (track != nullptr);
        auto* fader = vibe::model::findFader (*track);
        auto* compressor = dynamic_cast<vibe::audio::BuiltinCompressorPlugin*> (
            vibe::model::findDevice (f.project().edit(), compressorId)->plugin);
        REQUIRE (fader != nullptr);
        REQUIRE (compressor != nullptr);

        const tracktion::PluginInitialisationInfo info{tracktion::TimePosition(), 48000.0, blockSize};
        juce::AudioBuffer<float> buffer (2, blockSize);
        tracktion::MidiMessageArray midi;
        const auto process = [&] (tracktion::Plugin& plugin, bool rendering)
        {
            for (int ch = 0; ch < 2; ++ch)
                buffer.copyFrom (ch, 0, tone.data(), blockSize);
            const tracktion::PluginRenderContext context (&buffer, juce::AudioChannelSet::stereo(), 0, blockSize, &midi,
                                                          0.0, tracktion::TimeRange(), true, false, rendering, false);
            const vibe::test::ScopedAllocationCount count;
            plugin.applyToBuffer (context);
            return count.count();
        };
        for (tracktion::Plugin* plugin :
             {static_cast<tracktion::Plugin*> (fader), static_cast<tracktion::Plugin*> (compressor)})
        {
            plugin->baseClassInitialise (info);
            for (int i = 0; i < 50; ++i)
                CHECK (process (*plugin, false) == 0);
            plugin->baseClassDeinitialise();
        }
        std::array<std::vector<float>, SignalTap::numChannels> samples;
        CHECK (fader->signalTap()->read (samples) == 50 * blockSize);
        CHECK (compressor->takeGainReductionDb() > 5.0f);

        // An offline render is not live data.
        for (tracktion::Plugin* plugin :
             {static_cast<tracktion::Plugin*> (fader), static_cast<tracktion::Plugin*> (compressor)})
        {
            plugin->baseClassInitialise (info);
            CHECK (process (*plugin, true) == 0);
            plugin->baseClassDeinitialise();
        }
        CHECK (fader->signalTap()->read (samples) == 0);
        CHECK (compressor->takeGainReductionDb() <= 0.0f);
    }
}

TEST_CASE ("T-127 AC3 nothing is captured or sent without a watch", "[live][realtime]")
{
    Fixture f (vibe::AudioDeviceMode::nullRealtime);
    const auto track = f.track();
    f.tone (track, 1000.0);
    const auto compressor = f.effect (track, "compressor");
    auto* plugin = dynamic_cast<vibe::audio::BuiltinCompressorPlugin*> (
        vibe::model::findDevice (f.project().edit(), compressor)->plugin);
    REQUIRE (plugin != nullptr);
    auto* trackObject = vibe::model::findTrack (f.project().edit(), track);
    const auto faderTap = vibe::model::findFader (*trackObject)->signalTap();
    const auto masterTap = vibe::masterSignalTap (f.testEngine.engine());
    const auto deviceTap = f.tapOf (compressor);

    const auto nothingCaptured = [&]
    {
        std::array<std::vector<float>, SignalTap::numChannels> samples;
        for (const auto& tap : {faderTap, masterTap, deviceTap})
        {
            CHECK_FALSE (tap->isActive());
            (void)tap->read (samples); // what was captured before the watch ended
        }
        (void)plugin->takeGainReductionDb();
        f.updateFor (0.3);
        for (const auto& tap : {faderTap, masterTap, deviceTap})
            CHECK (tap->read (samples) == 0);
        CHECK (plugin->takeGainReductionDb() <= 0.0f);
    };

    f.call ("transport.play");
    REQUIRE (
        f.updateUntil ([&] { return f.call ("mixer.getMeters").at ("master").at ("peakDb").get<double>() > -40.0; }));
    nothingCaptured();
    CHECK (f.messages.empty());
    CHECK (f.watches().empty());

    f.call ("live.watch", {{"deviceId", compressor}});
    f.call ("live.watch", {{"trackId", track}});
    f.call ("live.watch", {{"trackId", "master"}});
    REQUIRE (f.updateUntil ([&] { return f.latest["master"].output.peakDb > -40.0; }));
    CHECK (f.call ("live.unwatch", {{"deviceId", compressor}}).at ("stopped") == true);
    CHECK (f.call ("live.unwatch", {{"trackId", track}}).at ("stopped") == true);
    CHECK (f.call ("live.unwatch", {{"trackId", "master"}}).at ("stopped") == true);
    CHECK (f.call ("live.unwatch", {{"trackId", "master"}}).at ("stopped") == false);
    const auto sent = f.messages[0];
    nothingCaptured();
    CHECK (f.messages[0] == sent);
}

TEST_CASE ("T-127 watching changes nothing in the project and has clear errors and a limit", "[live][commands]")
{
    Fixture f;
    const auto track = f.track();
    const auto eq = f.effect (track, "eq");
    const auto history = f.call ("edit.getHistory");
    const auto project = f.call ("project.get");

    CHECK (f.errorOf ("live.watch", json::object()) == ErrorCode::invalidParams);
    CHECK (f.errorOf ("live.watch", {{"deviceId", eq}, {"trackId", track}}) == ErrorCode::invalidParams);
    CHECK (f.errorOf ("live.unwatch", json::object()) == ErrorCode::invalidParams);
    CHECK (f.errorOf ("live.watch", {{"deviceId", track}}) == ErrorCode::deviceNotFound);
    CHECK (f.errorOf ("live.watch", {{"trackId", eq}}) == ErrorCode::trackNotFound);
    CHECK (f.errorOf ("live.watch", {{"trackId", ""}}) == ErrorCode::trackNotFound);

    f.call ("live.watch", {{"trackId", "master"}});
    f.call ("live.watch", {{"trackId", "master"}}); // the same watch
    for (std::size_t i = 1; i < LiveWatches::maxPerOwner; ++i)
        f.call ("live.watch", {{"trackId", f.track()}});
    CHECK (f.errorOf ("live.watch", {{"deviceId", eq}}) == ErrorCode::limitExceeded);
    f.call ("live.watch", {{"trackId", "master"}});
    f.call ("live.watch", {{"deviceId", eq}}, 7); // another client has its own limit
    CHECK (f.call ("live.unwatch", {{"trackId", "master"}}).at ("stopped") == true);
    f.call ("live.watch", {{"deviceId", eq}});

    for (std::size_t i = 1; i < LiveWatches::maxPerOwner; ++i)
        f.call ("edit.undo"); // the further tracks
    CHECK (f.call ("project.get").at ("tracks") == project.at ("tracks"));
    CHECK (f.call ("edit.getHistory").value ("undoDescription", "") == history.value ("undoDescription", ""));
}

TEST_CASE ("T-127 several clients share a target; a late or slow one still learns that it is silent", "[live]")
{
    Fixture f;
    const auto eq = f.effect (f.track(), "eq");
    const auto tap = f.tapOf (eq);
    auto now = Clock::now();
    const auto step = [&] (int milliseconds)
    {
        now += std::chrono::milliseconds (milliseconds);
        f.update (now);
    };
    const auto tone = sine (1000.0, 1600, 48000.0, 0.5f);

    f.call ("live.watch", {{"deviceId", eq}}, 1);
    CHECK (tap->isActive());
    step (0);
    CHECK (f.messages[1] == 1); // the state at the start: silence
    CHECK (allAtFloor (f.latest[eq].output));
    step (33);
    CHECK (f.messages[1] == 1);

    f.call ("live.watch", {{"deviceId", eq}}, 2);
    step (33);
    CHECK (f.messages[1] == 1);
    CHECK (f.messages[2] == 1);

    feed (*tap, tone, tone);
    step (33);
    CHECK (f.messages[1] == 2);
    CHECK (f.messages[2] == 2);
    CHECK (f.latest[eq].output.peakDb == Approx (-6.0).margin (0.05));

    // Blocks longer than the interval: no message without news, and no gap in the data.
    step (33);
    CHECK (f.messages[1] == 2);

    // The sound stops being processed: silence after 250 ms, also for a client that missed the first message.
    f.slowClient = 2;
    step (300);
    CHECK (f.messages[1] == 3);
    CHECK (f.messages[2] == 2);
    CHECK (allAtFloor (f.latest[eq].output));
    step (33);
    CHECK (f.messages[1] == 3);
    f.slowClient.reset();
    step (33);
    CHECK (f.messages[1] == 3);
    CHECK (f.messages[2] == 3);
    step (33);
    CHECK (f.messages[2] == 3);

    // Processed silence counts as silence too.
    const std::vector<float> nothing (1600, 0.0f);
    feed (*tap, nothing, nothing);
    step (33);
    CHECK (f.messages[1] == 3);

    CHECK (f.call ("live.unwatch", {{"deviceId", eq}}, 1).at ("stopped") == true);
    CHECK (tap->isActive());
    f.dispatcher.releaseLiveWatchesOf (2); // disconnected
    CHECK_FALSE (tap->isActive());
    CHECK (f.watches().empty());
}

TEST_CASE ("T-127 the input spectrum is shifted by the device's latency", "[live][vst3]")
{
    Fixture f;
    f.dispatcher.context().pluginScanner().workerExecutable = juce::File (juce::String::fromUTF8 (VIBE_ENGINE_EXE));
    f.call ("plugins.scan", {{"paths", {juce::String::fromUTF8 (VIBE_TEST_PLUGINS_DIR).toStdString()}}});
    std::string gainId;
    const auto list = f.call ("plugins.list");
    for (const auto& plugin : list.at ("plugins"))
        if (plugin.at ("name") == "VibeTestGain")
            gainId = plugin.at ("id").get<std::string>();
    const auto device = f.effect (f.track(), gainId);
    auto* external =
        dynamic_cast<tracktion::ExternalPlugin*> (vibe::model::findDevice (f.project().edit(), device)->plugin);
    REQUIRE (external != nullptr);
    REQUIRE (external->getAudioPluginInstance() != nullptr);
    constexpr std::size_t latency = 4000;
    external->baseClassInitialise ({tracktion::TimePosition(), 48000.0, 256});
    external->getAudioPluginInstance()->setLatencySamples (static_cast<int> (latency));
    pumpMessageLoop (50); // Tracktion takes it over from the message loop
    REQUIRE (external->getLatencySeconds() > 0.0);
    const auto rate = static_cast<double> (latency) / external->getLatencySeconds();

    // A tone that began a moment ago; the device passes it on `latency` samples later.
    f.call ("live.watch", {{"deviceId", device}});
    std::vector<float> input (12000, 0.0f);
    const auto tone = sine (1000.0, 7000, rate, 0.5f);
    std::copy (tone.begin(), tone.end(), input.begin() + 5000);
    std::vector<float> output (input.size(), 0.0f);
    std::copy (input.begin(), input.end() - latency, output.begin() + latency);
    feed (*f.tapOf (device), input, output, rate);
    f.update();
    const auto& data = f.latest[device];
    REQUIRE (data.input.has_value());
    CHECK (withinOneBin (peakBin (data.output.spectrum), 1000.0));
    CHECK (data.input->spectrum == data.output.spectrum);
    CHECK (juce::exactlyEqual (data.input->peakDb, data.output.peakDb));
    external->baseClassDeinitialise();
}

TEST_CASE ("T-127 a watch ends when its device, track or project goes away", "[live][commands]")
{
    Fixture f;
    const auto track = f.track();
    const auto eq = f.effect (track, "eq");
    const auto filter = f.effect (track, "filter");
    const auto watchAll = [&]
    {
        f.call ("live.watch", {{"deviceId", filter}}, 5);
        f.call ("live.watch", {{"deviceId", eq}}, 5);
        f.call ("live.watch", {{"trackId", track}}, 6);
        f.call ("live.watch", {{"trackId", "master"}}, 6);
        CHECK (f.dispatcher.context().takeEndedLiveWatches().empty());
    };
    /** "client:id" of the ended watches, sorted. */
    const auto ended = [&]
    {
        std::vector<std::string> result;
        for (const auto& watch : f.dispatcher.context().takeEndedLiveWatches())
            result.push_back (std::to_string (watch.owner) + ":" + watch.target.id);
        std::sort (result.begin(), result.end());
        return result;
    };
    const auto sorted = [] (std::vector<std::string> ids)
    {
        std::sort (ids.begin(), ids.end());
        return ids;
    };
    watchAll();

    // Undoing the creation of the filter.
    const auto filterTap = f.tapOf (filter);
    CHECK (filterTap->isActive());
    f.call ("edit.undo");
    f.update(); // before anyone asked for the ended watches
    CHECK (ended() == std::vector<std::string>{"5:" + filter});
    CHECK_FALSE (filterTap->isActive());
    f.call ("edit.redo"); // back, but not watched
    CHECK (ended().empty());
    CHECK (f.call ("live.unwatch", {{"deviceId", filter}}, 5).at ("stopped") == false);

    f.call ("device.remove", {{"deviceId", eq}});
    CHECK (ended() == std::vector<std::string>{"5:" + eq});
    f.call ("edit.undo");
    f.call ("live.watch", {{"deviceId", eq}}, 5);
    CHECK (f.tapOf (eq)->isActive());

    f.call ("track.delete", {{"trackId", track}});
    CHECK (ended() == sorted ({"5:" + eq, "6:" + track}));
    f.call ("edit.undo");
    watchAll();

    // Moving the track into a group keeps the watches, although Tracktion makes its plugins anew.
    f.call ("track.group", {{"trackIds", {track}}});
    CHECK (ended().empty());
    f.update();
    const auto fader = vibe::model::findFader (*vibe::model::findTrack (f.project().edit(), track));
    REQUIRE (fader != nullptr);
    CHECK (fader->signalTap()->isActive());

    f.call ("project.new");
    CHECK (ended() == sorted ({"5:" + eq, "5:" + filter, "6:" + track, "6:master"}));
    CHECK (ended().empty());
    CHECK (f.watches().empty());
    CHECK_FALSE (vibe::masterSignalTap (f.testEngine.engine())->isActive());
}

TEST_CASE ("T-127 live.getData measures a device or track once, without a watch", "[live][realtime]")
{
    Fixture f (vibe::AudioDeviceMode::nullRealtime);
    const auto track = f.track();
    f.tone (track, 1000.0, 0.25f); // -12.04 dBFS
    const auto eq = f.effect (track, "eq");
    f.set (eq, "mid1Freq", 1000.0);
    f.set (eq, "mid1Gain", 6.0);
    const auto levels = [] (const json& signal) { return signal.at ("spectrum").get<std::vector<double>>(); };
    const auto silent = [&] (const json& signal)
    {
        const auto spectrum = levels (signal);
        return signal.at ("peakDb") == floorDb &&
               std::all_of (spectrum.begin(), spectrum.end(), [] (double db) { return db <= floorDb; });
    };

    // Stopped: an answer all the same, and it says why it is silent.
    const auto stopped = f.call ("live.getData", {{"deviceId", eq}});
    CHECK (stopped.at ("playing") == false);
    CHECK (silent (stopped.at ("input")));
    CHECK (silent (stopped.at ("output")));

    f.call ("transport.play");
    pumpMessageLoop (300);
    const auto history = f.call ("edit.getHistory");
    const auto start = Clock::now();
    const auto data = f.call ("live.getData", {{"deviceId", eq}});
    CHECK (Clock::now() - start < std::chrono::seconds (2));
    CHECK (data.at ("playing") == true);
    CHECK (data.at ("deviceId") == eq);
    CHECK_FALSE (data.contains ("trackId"));
    CHECK_FALSE (data.contains ("gainReductionDb"));
    CHECK (data.at ("input").at ("peakDb").get<double>() == Approx (-12.04).margin (0.2));
    CHECK (data.at ("output").at ("peakDb").get<double>() == Approx (-6.04).margin (0.3));

    // By default 30 third-octave bands.
    const auto frequencies = data.at ("frequencies").get<std::vector<double>>();
    const auto in = levels (data.at ("input"));
    const auto out = levels (data.at ("output"));
    REQUIRE (frequencies.size() == 30);
    REQUIRE (in.size() == 30);
    REQUIRE (out.size() == 30);
    const auto loudest =
        static_cast<std::size_t> (std::distance (out.begin(), std::max_element (out.begin(), out.end())));
    INFO (data.dump());
    CHECK (std::abs (std::log2 (frequencies[loudest] / 1000.0)) <= 1.0 / 6.0 + 0.01);
    CHECK (in[loudest] == Approx (-12.04).margin (1.6));
    CHECK (out[loudest] - in[loudest] == Approx (6.0).margin (0.3));
    CHECK (data.dump().size() < 1200);

    const auto full = f.call ("live.getData", {{"trackId", track}, {"fullSpectrum", true}});
    CHECK (full.at ("trackId") == track);
    CHECK_FALSE (full.contains ("input"));
    CHECK (full.at ("frequencies").get<std::vector<double>>() == LiveSpectrum::frequencies());
    CHECK (withinOneBin (peakBin (levels (full.at ("output"))), 1000.0));

    // Nothing goes on listening, and nothing changed.
    CHECK (f.watches().empty());
    CHECK_FALSE (f.tapOf (eq)->isActive());
    CHECK (f.call ("edit.getHistory") == history);

    // A watched target: the client's stream gets every sample, too, and goes on.
    f.call ("live.watch", {{"deviceId", eq}}, 3);
    f.updateFor (0.4);
    CHECK (f.call ("live.getData", {{"deviceId", eq}}).at ("output").at ("peakDb").get<double>() ==
           Approx (-6.04).margin (0.3));
    CHECK (f.tapOf (eq)->isActive());
    f.update();
    CHECK (f.latest[eq].output.peakDb == Approx (-6.04).margin (0.3));
    f.call ("live.unwatch", {{"deviceId", eq}}, 3);

    f.call ("track.setMute", {{"trackId", track}, {"muted", true}});
    pumpMessageLoop (300);
    const auto muted = f.call ("live.getData", {{"trackId", track}});
    CHECK (muted.at ("playing") == true);
    CHECK (silent (muted.at ("output")));

    CHECK (f.errorOf ("live.getData", json::object()) == ErrorCode::invalidParams);
    CHECK (f.errorOf ("live.getData", {{"deviceId", eq}, {"trackId", track}}) == ErrorCode::invalidParams);
    CHECK (f.errorOf ("live.getData", {{"deviceId", track}}) == ErrorCode::deviceNotFound);
    CHECK (f.errorOf ("live.getData", {{"trackId", eq}}) == ErrorCode::trackNotFound);
}

TEST_CASE ("T-127 live.getData says that there is no audio device", "[live][commands]")
{
    Fixture f;
    const auto result = f.dispatcher.dispatch ("live.getData", {{"trackId", "master"}});
    REQUIRE_FALSE (result.ok());
    CHECK (result.error().code == ErrorCode::notSupported);
    CHECK (result.error().data == json{{"reason", "no_audio_device"}});
}

TEST_CASE ("T-127 a measurement ends without an answer when its target goes away", "[live]")
{
    Fixture f;
    const auto eq = f.effect (f.track(), "eq");
    const vibe::model::LiveTarget target{vibe::model::LiveTarget::Kind::device, eq};
    const auto tone = sine (1000.0, 1600);
    int calls = 0;
    const auto none = f.watches().capture (target,
                                           [&]
                                           {
                                               feed (*f.tapOf (eq), tone, tone);
                                               if (++calls == 2)
                                                   f.watches().endAll();
                                           });
    CHECK_FALSE (none.has_value());
    CHECK (calls == 2);
    CHECK_FALSE (f.watches().isCapturing());

    // It takes only samples from after its start: exactly one window of the new tone.
    f.call ("live.watch", {{"deviceId", eq}});
    const auto old = sine (100.0, 9600);
    feed (*f.tapOf (eq), old, old);
    const auto quiet = sine (1000.0, 960, 48000.0, 0.1f); // whole cycles
    const auto data = f.watches().capture (target, [&] { feed (*f.tapOf (eq), quiet, quiet); });
    REQUIRE (data.has_value());
    CHECK (data->output.peakDb == Approx (-20.0).margin (0.1));
    CHECK (data->output.spectrum[binOf (100.0)] < -60.0);
    f.update();
    CHECK (f.latest[eq].output.peakDb == Approx (0.0).margin (0.1)); // the watch has heard both
}

TEST_CASE ("T-127 the peak covers everything since the last update, however long ago", "[live]")
{
    Fixture f;
    const auto eq = f.effect (f.track(), "eq");
    f.call ("live.watch", {{"deviceId", eq}});
    const auto tap = f.tapOf (eq);
    const auto after = [&] (std::size_t samples, std::size_t spikeAt)
    {
        std::vector<float> input (samples, 0.01f);
        auto output = input;
        input[spikeAt] = -0.5f;
        output[spikeAt] = 0.9f;
        feed (*tap, input, output);
        f.update();
        REQUIRE (f.latest[eq].input.has_value());
        CHECK (f.latest[eq].input->peakDb == Approx (-6.0).margin (0.05));
        CHECK (f.latest[eq].output.peakDb == Approx (-0.9).margin (0.05));
        // Once only.
        const std::vector<float> quiet (512, 0.01f);
        feed (*tap, quiet, quiet);
        f.update();
        CHECK (f.latest[eq].input->peakDb == Approx (-40.0).margin (0.05));
        CHECK (f.latest[eq].output.peakDb == Approx (-40.0).margin (0.05));
    };
    after (30000, 100);                           // before the last spectrum window (8192 samples)
    after (3 * SignalTap::capacityFrames, 70000); // longer than the FIFO: dropped, but not forgotten
}

TEST_CASE ("T-127 many targets share a fixed number of measurements per update", "[live]")
{
    Fixture f;
    constexpr auto most = LiveWatches::maxMeasuredPerUpdate;
    constexpr std::size_t numTargets = 2 * most + 4;
    std::vector<std::string> devices;
    std::string track;
    for (std::size_t i = 0; i < numTargets; ++i)
    {
        if (i % 5 == 0)
            track = f.track();
        devices.push_back (f.effect (track, "eq"));
        f.call ("live.watch", {{"deviceId", devices.back()}}, 1 + i % 3); // several clients
    }
    f.call ("live.watch", {{"trackId", "master"}}, 1); // silent
    std::map<std::string, int> updates;
    const auto update = [&]
    {
        std::size_t sent = 0;
        f.watches().update (Clock::now(),
                            [&] (const vibe::schema::LiveDataParams& data, const std::vector<LiveWatches::Owner>&)
                            {
                                if (data.output.peakDb > floorDb)
                                {
                                    ++sent;
                                    ++updates[*data.deviceId];
                                }
                                return std::vector<LiveWatches::Owner>{};
                            });
        return sent;
    };
    const auto tone = sine (1000.0, 1600, 48000.0, 0.5f);
    const auto play = [&] (std::size_t count)
    {
        for (std::size_t i = 0; i < count; ++i)
            feed (*f.tapOf (devices[i]), tone, tone);
    };

    constexpr std::size_t rounds = 10;
    for (std::size_t i = 0; i < rounds; ++i)
    {
        play (numTargets);
        CHECK (update() == most);
    }
    REQUIRE (updates.size() == numTargets); // each in its turn
    for (const auto& [device, count] : updates)
    {
        INFO (device);
        CHECK (count == static_cast<int> (rounds * most / numTargets));
    }

    // As many as fit get every update, however many silent ones there are.
    f.watches().endAll();
    for (std::size_t i = 0; i < numTargets; ++i)
        f.call ("live.watch", {{"deviceId", devices[i]}}, 1);
    for (int i = 0; i < 3; ++i)
    {
        play (most - 1);
        CHECK (update() == most - 1);
    }
}

TEST_CASE ("T-127 the buffers of a deleted device are freed", "[live][realtime]")
{
    const auto mode = GENERATE (vibe::AudioDeviceMode::none, vibe::AudioDeviceMode::nullRealtime);
    Fixture f (mode);
    const auto track = f.track();
    const auto kept = f.effect (track, "eq");
    const auto deleted = f.effect (track, "filter");
    if (mode == vibe::AudioDeviceMode::nullRealtime)
    {
        f.tone (track, 1000.0);
        f.call ("transport.play"); // a graph uses the taps
        pumpMessageLoop (200);
    }
    f.call ("live.watch", {{"deviceId", deleted}});
    f.call ("live.watch", {{"deviceId", kept}});
    f.call ("live.unwatch", {{"deviceId", kept}});
    const std::weak_ptr<SignalTap> deletedTap = f.tapOf (deleted);
    const std::weak_ptr<SignalTap> keptTap = f.tapOf (kept);

    f.call ("device.remove", {{"deviceId", deleted}});
    if (mode == vibe::AudioDeviceMode::nullRealtime)
    {
        // Tracktion keeps a replaced graph until it replaces the next one.
        pumpMessageLoop (200);
        f.effect (track, "chorus");
        pumpMessageLoop (200);
        f.call ("edit.undo");
    }
    CHECK (f.updateUntil (
        [&]
        {
            (void)f.dispatcher.context().takeEndedLiveWatches(); // after every command, and while a client watches
            return deletedTap.expired();
        }));
    CHECK_FALSE (keptTap.expired());

    // Undo brings the device back, with a tap that works.
    f.call ("edit.undo");
    f.call ("live.watch", {{"deviceId", deleted}});
    if (mode == vibe::AudioDeviceMode::nullRealtime)
        CHECK (f.updateUntil ([&] { return f.latest[deleted].output.peakDb > -40.0; }));
}

TEST_CASE ("T-127 a group is watched like a track: the sum behind its effects, volume and mute",
           "[live][groups][realtime]")
{
    Fixture f (vibe::AudioDeviceMode::nullRealtime);
    const auto a = f.track();
    const auto b = f.track();
    f.tone (a, 440.0, 0.25f);
    f.tone (b, 3520.0, 0.25f);
    const auto groupOf = [&] (const json& ids)
    { return f.call ("track.group", {{"trackIds", ids}}).at ("group").at ("id").get<std::string>(); };
    const auto inner = groupOf ({a, b});
    const auto outer = groupOf ({inner});
    const auto eq = f.effect (inner, "eq");
    f.set (eq, "mid1Freq", 440.0);
    f.set (eq, "mid1Gain", 6.0);
    f.call ("mixer.setVolume", {{"trackId", inner}, {"volumeDb", -10.0}});
    f.call ("mixer.setVolume", {{"trackId", outer}, {"volumeDb", -5.0}});
    for (const auto& id : {a, b, inner, outer})
        f.call ("live.watch", {{"trackId", id}});
    f.call ("live.watch", {{"deviceId", eq}});
    f.call ("transport.play");

    constexpr double sineDb = -12.04;
    const auto level = [&] (const std::string& id, double frequency)
    {
        const auto& spectrum = f.latest[id].output.spectrum;
        return spectrum.empty() ? floorDb
                                : *std::max_element (spectrum.begin() + static_cast<long> (binOf (frequency)) - 1,
                                                     spectrum.begin() + static_cast<long> (binOf (frequency)) + 2);
    };
    const auto reads = [&] (const std::string& id, double frequency, double expected)
    { return std::abs (level (id, frequency) - expected) <= 1.6; };
    const auto settles = [&] (const std::string& id, double low, double high)
    {
        const auto settled = f.updateUntil ([&] { return reads (id, 440.0, low) && reads (id, 3520.0, high); });
        INFO (id << ": " << level (id, 440.0) << " and " << level (id, 3520.0) << " dB, expected " << low << " and "
                 << high);
        CHECK (settled);
    };
    settles (inner, sineDb + 6.0 - 10.0, sineDb - 10.0);
    settles (outer, sineDb + 6.0 - 15.0, sineDb - 15.0); // as heard: through both groups
    CHECK (f.call ("live.getData", {{"trackId", inner}}).at ("output").at ("peakDb").get<double>() ==
           Approx (f.latest[inner].output.peakDb).margin (0.5));

    // As a meter, and unlike an analysis render: mute counts, also the group's own.
    f.call ("track.setMute", {{"trackId", b}, {"muted", true}});
    CHECK (f.updateUntil ([&] { return level (inner, 3520.0) < -60.0 && reads (inner, 440.0, sineDb - 4.0); }));
    f.call ("track.setMute", {{"trackId", inner}, {"muted", true}});
    CHECK (f.updateUntil (
        [&]
        {
            return allAtFloor (f.latest[inner].output) && allAtFloor (f.latest[outer].output) &&
                   allAtFloor (f.latest[a].output) && allAtFloor (f.latest[eq].output);
        }));
    f.call ("track.setMute", {{"trackId", inner}, {"muted", false}});

    // Moved out of its group, a track keeps its watch and leaves the group's sum.
    f.call ("track.setMute", {{"trackId", b}, {"muted", false}});
    f.call ("track.move", {{"trackId", b}, {"index", 3}, {"parentId", nullptr}});
    CHECK (f.dispatcher.context().takeEndedLiveWatches().empty());
    CHECK (f.updateUntil ([&] { return level (inner, 3520.0) < -60.0 && reads (b, 3520.0, sineDb); }));
    // The group with everything in it, out of the outer one: the EQ goes on.
    f.call ("track.move", {{"trackId", inner}, {"index", 1}, {"parentId", nullptr}});
    CHECK (f.dispatcher.context().takeEndedLiveWatches().empty());
    CHECK (f.updateUntil (
        [&]
        {
            return allAtFloor (f.latest[outer].output) && reads (eq, 440.0, sineDb + 6.0) &&
                   reads (inner, 440.0, sineDb - 4.0);
        }));

    // Deleting a group deletes what is in it, and ends the watches of all of that.
    f.call ("track.delete", {{"trackId", inner}});
    std::vector<std::string> ended;
    for (const auto& watch : f.dispatcher.context().takeEndedLiveWatches())
        ended.push_back (watch.target.id);
    std::sort (ended.begin(), ended.end());
    std::vector<std::string> expected{a, eq, inner};
    std::sort (expected.begin(), expected.end());
    CHECK (ended == expected);
}

TEST_CASE ("T-169 a watched drum synth reports which drums were hit", "[live][realtime][drumsynth]")
{
    Fixture f (vibe::AudioDeviceMode::nullRealtime);
    const auto track = f.track ("midi");
    const auto drums = f.call ("device.addInstrument", {{"trackId", track}, {"pluginId", "drumSynth"}})
                           .at ("device")
                           .at ("id")
                           .get<std::string>();
    using vibe::schema::DrumSynthDrum;
    std::map<DrumSynthDrum, std::vector<std::int64_t>> hits;
    const auto collect = [&] (double seconds)
    {
        hits.clear();
        const auto deadline = Clock::now() + std::chrono::duration<double> (seconds);
        while (Clock::now() < deadline)
        {
            f.latest.clear();
            f.updateFor (0.03);
            if (const auto data = f.latest.find (drums); data != f.latest.end())
            {
                REQUIRE (data->second.drumHits.has_value());
                for (const auto& hit : *data->second.drumHits)
                    hits[hit.drum].push_back (hit.velocity);
            }
        }
    };
    const auto strike = [&] (int pitch, int velocity)
    { f.call ("track.playNote", {{"trackId", track}, {"pitch", pitch}, {"velocity", velocity}}); };

    // Struck before anybody watched: not reported later.
    strike (36, 127);
    pumpMessageLoop (200);
    f.call ("live.watch", {{"deviceId", drums}});
    collect (0.3);
    CHECK (hits.empty());

    // Each hit once, although the drums go on sounding. A key without a drum: nothing.
    strike (49, 100);
    strike (38, 30);
    strike (60, 100);
    collect (0.8);
    CHECK (hits == decltype (hits){{DrumSynthDrum::cymbal, {100}}, {DrumSynthDrum::snare, {30}}});

    // From a clip, too. All of a bar's sixteenths are seen, although the cymbal rings on.
    const auto clip =
        f.call ("clip.createMidi", {{"trackId", track}, {"start", 0}, {"length", 4}}).at ("clip").at ("id");
    json notes = json::array();
    for (int i = 0; i < 16; ++i)
        notes.push_back ({{"pitch", 42}, {"start", 0.25 * i}, {"length", 0.1}, {"velocity", 50 + i}});
    f.call ("notes.add", {{"clipId", clip}, {"notes", notes}});
    f.call ("transport.play");
    collect (2.6);
    REQUIRE (hits.size() == 1);
    std::vector<std::int64_t> expected;
    for (int i = 0; i < 16; ++i)
        expected.push_back (50 + i);
    CHECK (hits[DrumSynthDrum::closedHat] == expected);
    f.call ("transport.stop");

    // A muted track plays nothing.
    f.call ("track.setMute", {{"trackId", track}, {"muted", true}});
    pumpMessageLoop (200);
    strike (36, 100);
    collect (0.4);
    CHECK (hits.empty());
    f.call ("track.setMute", {{"trackId", track}, {"muted", false}});
    f.call ("device.setBypass", {{"deviceId", drums}, {"bypassed", true}});
    pumpMessageLoop (200);
    strike (36, 100);
    collect (0.4);
    CHECK (hits.empty());
    f.call ("device.setBypass", {{"deviceId", drums}, {"bypassed", false}});
    f.call ("live.unwatch", {{"deviceId", drums}});
    pumpMessageLoop (300);

    // An agent asks once: what was hit while it listened. Other devices and tracks have no such list.
    f.call ("transport.setPosition", {{"position", 0}});
    f.call ("transport.play");
    const auto data = f.call ("live.getData", {{"deviceId", drums}});
    INFO (data.dump());
    REQUIRE (data.at ("drumHits").size() == 1);
    CHECK (data.at ("drumHits").at (0).at ("drum") == "closedHat");
    CHECK (data.at ("drumHits").at (0).at ("velocity").get<int>() >= 50);
    CHECK_FALSE (f.call ("live.getData", {{"trackId", track}}).contains ("drumHits"));
    f.call ("transport.stop");
    pumpMessageLoop (300);
    CHECK (f.call ("live.getData", {{"deviceId", drums}}).at ("drumHits").empty());
}
