// T-206: renders and exports are complete from the first to the last sample when a plugin has latency.
// AC1: a render with a latent plugin equals the one without it, sample for sample: latencies around the block size,
//      several block sizes, from the song start and from mid-song, on the track, on another track, on the master.
// AC2: export.audio (WAV, MP3, the mix, a track, a group) and analysis.analyze near beat 0.
// Also: the end and the exact length, ranges shorter than a block.

#include "support/AudioFixtures.h"
#include "support/TestEngine.h"
#include "vibe/analysis/AnalysisRender.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/Project.h"
#include "vibe/model/Tracks.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <utility>
#include <vector>

using nlohmann::json;
using vibe::commands::CommandDispatcher;
namespace te = tracktion;

namespace
{
const juce::Identifier latencyProperty ("t206Latency");

/** Passes its input on unchanged, a number of samples (its property `latencyProperty`) late, which it reports. */
class LatePlugin final : public te::Plugin
{
public:
    explicit LatePlugin (te::PluginCreationInfo info)
        : te::Plugin (info)
    {
    }
    ~LatePlugin() override { notifyListenersOfDeletion(); }
    static const char* getPluginName() { return "T-206 late plugin"; }
    static constexpr const char* xmlTypeName = "t206LatePlugin";

    juce::String getName() const override { return getPluginName(); }
    juce::String getPluginType() override { return xmlTypeName; }
    juce::String getSelectableDescription() override { return getPluginName(); }
    double getLatencySeconds() override { return latency() / rate; }
    void initialise (const te::PluginInitialisationInfo& info) override
    {
        rate = info.sampleRate;
        for (auto& channel : delayed)
            channel.assign (static_cast<std::size_t> (std::max (1, latency())), 0.0f);
        position = 0;
    }
    void deinitialise() override {}
    void applyToBuffer (const te::PluginRenderContext& context) override
    {
        if (latency() == 0)
            return;
        for (int i = 0; i < context.bufferNumSamples; ++i)
        {
            for (int ch = 0; ch < std::min (2, context.destBuffer->getNumChannels()); ++ch)
            {
                auto* const sample = context.destBuffer->getWritePointer (ch, context.bufferStartSample + i);
                *sample = std::exchange (delayed[static_cast<std::size_t> (ch)][position], *sample);
            }
            position = (position + 1) % delayed[0].size();
        }
    }

private:
    [[nodiscard]] int latency() const { return state.getProperty (latencyProperty); }

    double rate = 48000.0;
    std::array<std::vector<float>, 2> delayed;
    std::size_t position = 0;
};

/** Reproducible noise, different in both channels, loud from the first sample on: every sample is distinct. */
juce::AudioBuffer<float> noise (double seconds, double sampleRate)
{
    juce::Random random (206);
    juce::AudioBuffer<float> buffer (2, static_cast<int> (seconds * sampleRate));
    for (int ch = 0; ch < 2; ++ch)
        for (int i = 0; i < buffer.getNumSamples(); ++i)
            buffer.setSample (ch, i, 0.1f + 0.3f * random.nextFloat());
    return buffer;
}

/** The first sample that differs, "" if there is none and the lengths are equal. */
std::string difference (const juce::AudioBuffer<float>& actual, const juce::AudioBuffer<float>& expected)
{
    if (actual.getNumSamples() != expected.getNumSamples())
        return "length " + std::to_string (actual.getNumSamples()) + " instead of " +
               std::to_string (expected.getNumSamples());
    int wrong = 0;
    int first = -1;
    int last = -1;
    for (int i = 0; i < actual.getNumSamples(); ++i)
        if (std::abs (actual.getSample (0, i) - expected.getSample (0, i)) > 1.0e-6f ||
            std::abs (actual.getSample (1, i) - expected.getSample (1, i)) > 1.0e-6f)
        {
            ++wrong;
            last = i;
            if (first < 0)
                first = i;
        }
    if (wrong == 0)
        return {};
    return std::to_string (wrong) + " wrong samples from " + std::to_string (first) + " to " + std::to_string (last);
}

/** Two tracks with audio from beat 0 on: "loud", which is in a group, and "other", which is muted. */
struct Fixture
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher{testEngine.engine()};
    double fileRate;
    std::string loud;
    std::string other;
    std::string group;

    explicit Fixture (double sampleRate = 48000.0, double seconds = 3.0)
        : fileRate (sampleRate)
    {
        testEngine.engine().getPluginManager().createBuiltInType<LatePlugin>();
        dispatcher.registerCustomCommand ({"test.insertLatePlugin", true},
                                          [this] (auto&, const json& params)
                                          {
                                              insertLatePlugin (params.at ("trackId"), params.at ("latency"));
                                              return json::object();
                                          });
        run ("project.new");
        const auto wav = testEngine.tempDir().file ("noise.wav");
        REQUIRE (vibe::test::writeWav (wav, noise (seconds, fileRate), fileRate, 32));
        loud = audioTrack (wav);
        other = audioTrack (wav);
        run ("track.setMute", {{"trackId", other}, {"muted", true}});
        group = run ("track.group", {{"trackIds", {loud}}, {"name", "Group"}}).at ("group").at ("id");
    }

    json run (std::string_view method, const json& params = json::object())
    {
        const auto result = dispatcher.dispatch (method, params);
        INFO (std::string (method) << " " << params.dump() << " -> " << result.toJson().dump());
        REQUIRE (result.ok());
        vibe::test::pumpMessageLoop (5);
        return result.value();
    }

    std::string audioTrack (const juce::File& wav)
    {
        const std::string id = run ("track.create", {{"kind", "audio"}}).at ("track").at ("id");
        run ("clip.importAudio", {{"trackId", id}, {"filePath", wav.getFullPathName().toStdString()}, {"start", 0}});
        return id;
    }

    te::Edit& edit() { return dispatcher.context().requireProject().edit(); }

    /** Inserts a late plugin at the start of the devices of a track or group, or of the master (""). setLatency()
        changes it. */
    te::Plugin::Ptr makeLate (const std::string& trackId, int latency)
    {
        run ("test.insertLatePlugin", {{"trackId", trackId}, {"latency", latency}});
        return std::exchange (inserted, nullptr);
    }

    static void setLatency (te::Plugin& plugin, int latency)
    {
        plugin.state.setProperty (latencyProperty, latency, nullptr);
    }

    juce::AudioBuffer<float> render (double startSecond, double endSecond, int blockSize = 512, double sampleRate = 0.0)
    {
        vibe::analysis::AnalysisRenderOptions options;
        options.sampleRate = sampleRate > 0.0 ? sampleRate : fileRate;
        options.blockSize = blockSize;
        auto result = vibe::analysis::renderEditForAnalysis (
            edit(), {te::TimePosition::fromSeconds (startSecond), te::TimePosition::fromSeconds (endSecond)}, options,
            true);
        INFO (result.message);
        REQUIRE (result.ok());
        return std::move (result.audio);
    }

    /** export.audio's file. */
    juce::File exported (const std::string& name, json params)
    {
        const auto file = testEngine.tempDir().file (name);
        params["path"] = file.getFullPathName().toStdString();
        run ("export.audio", params);
        return file;
    }

private:
    void insertLatePlugin (const std::string& trackId, int latency)
    {
        auto* const track = vibe::model::findTrack (edit(), trackId);
        REQUIRE ((track != nullptr || trackId.empty()));
        inserted = edit().getPluginCache().createNewPlugin (LatePlugin::xmlTypeName, {});
        REQUIRE (inserted != nullptr);
        setLatency (*inserted, latency);
        (track != nullptr ? track->pluginList : edit().getMasterPluginList()).insertPlugin (inserted, 0, nullptr);
    }

    te::Plugin::Ptr inserted;
};

juce::MemoryBlock bytesOf (const juce::File& file)
{
    juce::MemoryBlock bytes;
    REQUIRE (file.loadFileAsData (bytes));
    REQUIRE (bytes.getSize() > 1000);
    return bytes;
}
} // namespace

TEST_CASE ("T-206 AC1 a render with a latent plugin equals the one without it from sample 0", "[render][latency]")
{
    Fixture f;
    struct Case
    {
        int blockSize;
        std::vector<int> latencies;
    };
    // Below, equal to and above the block size, also multiples of it.
    const std::vector<Case> cases{{512, {1, 333, 511, 512, 513, 1332, 1536}}, {64, {30, 64, 333}}, {4096, {333, 5000}}};
    const std::vector<std::pair<double, double>> ranges{{0.0, 0.25}, {1.2345, 1.5}};

    std::vector<juce::AudioBuffer<float>> expected; // rendered without the plugin
    for (const auto& [blockSize, latencies] : cases)
        for (const auto& [start, end] : ranges)
        {
            const auto& audio = expected.emplace_back (f.render (start, end, blockSize));
            REQUIRE (audio.getNumSamples() == static_cast<int> (std::llround ((end - start) * 48000.0)));
            // The signal is loud in the first and in the last sample, so nothing missing goes unnoticed.
            REQUIRE (audio.getSample (0, 0) > 0.05f);
            REQUIRE (audio.getSample (0, audio.getNumSamples() - 1) > 0.05f);
        }

    const auto late = f.makeLate (f.loud, 0);
    std::size_t index = 0;
    for (const auto& [blockSize, latencies] : cases)
        for (const auto& [start, end] : ranges)
        {
            const auto& audio = expected[index++];
            for (const auto latency : latencies)
            {
                Fixture::setLatency (*late, latency);
                INFO ("block size " << blockSize << ", latency " << latency << ", from " << start << " s");
                CHECK (difference (f.render (start, end, blockSize), audio) == "");
            }
        }
}

TEST_CASE ("T-206 AC1 the latent plugin can be on the master, on a group or on another, muted track",
           "[render][latency]")
{
    Fixture f;
    const auto expected = f.render (0.0, 0.25);
    SECTION ("master")
    {
        f.makeLate ("", 333);
    }
    SECTION ("group")
    {
        f.makeLate (f.group, 333);
    }
    SECTION ("another track")
    {
        f.makeLate (f.other, 333);
    }
    SECTION ("everywhere, 1332 samples in all")
    {
        f.makeLate ("", 333);
        f.makeLate (f.group, 333);
        f.makeLate (f.loud, 666);
        f.makeLate (f.other, 50);
    }
    CHECK (difference (f.render (0.0, 0.25), expected) == "");
}

TEST_CASE ("T-206 AC1 ranges shorter than a block are complete and have their exact length", "[render][latency]")
{
    Fixture f;
    const auto late = f.makeLate (f.loud, 0);
    for (const auto samples : {1, 100, 500})
    {
        const auto end = 1.0 + samples / 48000.0;
        Fixture::setLatency (*late, 0);
        const auto expected = f.render (1.0, end);
        REQUIRE (expected.getNumSamples() == samples);
        REQUIRE (expected.getMagnitude (0, samples) > 0.05f);
        for (const auto latency : {50, 500, 512, 1332})
        {
            Fixture::setLatency (*late, latency);
            INFO (samples << " samples, latency " << latency);
            CHECK (difference (f.render (1.0, end), expected) == "");
        }
    }
}

TEST_CASE ("T-206 AC1 latency does not change the length of a range that ends between two samples", "[render][latency]")
{
    // One bar at 128 BPM and 44.1 kHz is 82687.5 samples. With the latency added in seconds, rounding errors decided
    // whether bar 16 became 82688 or 82687 samples long.
    Fixture f (44100.0, 32.0);
    const auto barSeconds = 240.0 / 128.0;
    const auto expected = f.render (15 * barSeconds, 16 * barSeconds);
    const auto late = f.makeLate (f.loud, 1);
    for (const auto latency : {1, 333, 512, 999})
    {
        Fixture::setLatency (*late, latency);
        INFO ("latency " << latency);
        CHECK (difference (f.render (15 * barSeconds, 16 * barSeconds), expected) == "");
    }
}

TEST_CASE ("T-206 AC2 WAV and MP3 exports are the same with a latent plugin", "[export][latency]")
{
    Fixture f;
    // The mix from the song start and from mid-song (beats at 120 BPM), a track and a group.
    const std::vector<std::pair<std::string, json>> targets{
        {"mix", {{"start", 0}, {"end", 1}}},
        {"middle", {{"start", 1.3}, {"end", 2.3}}},
        {"track", {{"start", 0}, {"end", 1}, {"trackIds", {f.loud}}}},
        {"group", {{"start", 0}, {"end", 1}, {"trackIds", {f.group}}}},
        {"song", json::object()}};
    const auto exportAll = [&] (const std::string& suffix)
    {
        std::vector<std::pair<std::string, juce::MemoryBlock>> files;
        for (const auto& [name, params] : targets)
            for (const auto* const format : {"wav", "mp3"})
            {
                auto withFormat = params;
                withFormat["format"] = format;
                files.emplace_back (name + " " + format,
                                    bytesOf (f.exported (name + suffix + "." + format, withFormat)));
            }
        return files;
    };

    const auto expected = exportAll ("");
    f.makeLate (f.loud, 333);
    f.makeLate ("", 400);
    const auto actual = exportAll ("-late");
    REQUIRE (actual.size() == expected.size());
    for (std::size_t i = 0; i < actual.size(); ++i)
    {
        INFO (expected[i].first);
        const bool sameBytes = actual[i].second == expected[i].second; // not in CHECK: it would print the files
        CHECK (sameBytes);
    }
}

TEST_CASE ("T-206 AC2 analysis.analyze near beat 0 measures the same with a latent plugin", "[analysis][latency]")
{
    Fixture f;
    // A click on the first sample only: without its first block the range is silent.
    juce::AudioBuffer<float> click (2, 48000);
    click.clear();
    click.setSample (0, 0, 0.5f);
    click.setSample (1, 0, 0.5f);
    const auto wav = f.testEngine.tempDir().file ("click.wav");
    REQUIRE (vibe::test::writeWav (wav, click, 48000.0, 32));
    f.run ("track.setMute", {{"trackId", f.loud}, {"muted", true}});
    const auto track = f.audioTrack (wav);

    const std::vector<json> requests{{{"start", 0}, {"end", 1}},
                                     {{"start", 0}, {"end", 1}, {"target", "tracks"}, {"trackIds", {track}}}};
    std::vector<json> expected;
    for (const auto& request : requests)
        expected.push_back (f.run ("analysis.analyze", request));
    CHECK (expected.front().at ("levels").at ("samplePeakDb").get<double>() > -10.0);
    f.makeLate (track, 333);
    for (std::size_t i = 0; i < requests.size(); ++i)
    {
        INFO (requests[i].dump());
        CHECK (f.run ("analysis.analyze", requests[i]) == expected[i]);
    }
}
