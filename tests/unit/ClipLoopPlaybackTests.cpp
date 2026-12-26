// T-120: edits of looped MIDI clips while a note sounds (docs/decisions/T-120.md, ADR T-120-1). A note that the edit
// silences ends, exactly once and at the right sample; a note that may go on is not touched.
//
// The audio thread is held between two blocks while a test edits, so the edit always comes at the same sample.

#include "support/TestEngine.h"
#include "vibe/analysis/OfflineRender.h"
#include "vibe/audio/NullAudioDevice.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/Project.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <string>
#include <thread>

using nlohmann::json;
using vibe::test::pumpMessageLoop;

namespace
{
constexpr double sampleRate = 48000.0;
constexpr double tempo = 240.0;
constexpr double samplesPerBeat = 12000.0;
constexpr float silence = 1.0e-4f;
constexpr float audible = 0.05f;

int sampleAt (double beat)
{
    return static_cast<int> (std::llround (beat * samplesPerBeat));
}

/** Copies the output to its place in the song and holds the audio thread between two blocks when told to. No
    allocation or locks; the wait is the purpose. */
class HoldingTap final : public vibe::audio::OutputTap
{
public:
    explicit HoldingTap (int capacity)
        : samples (2, capacity)
    {
        samples.clear();
    }

    void outputBlock (std::int64_t, const float* const* channels, int numChannels, int numSamples) noexcept override
    {
        auto end = std::int64_t{0};
        const auto* head = playHead.load();
        if (head != nullptr && head->isPlaying() && head->getPosition() >= 0)
        {
            const auto position = head->getPosition(); // of this block: it changes when the next one starts
            const auto todo = std::min<std::int64_t> (numSamples, samples.getNumSamples() - position);
            for (int ch = 0; todo > 0 && ch < std::min (numChannels, 2); ++ch)
                std::memcpy (samples.getWritePointer (ch, static_cast<int> (position)), channels[ch],
                             sizeof (float) * static_cast<std::size_t> (todo));
            end = position + numSamples;
        }
        if (end < holdAt.load())
            return;
        heldAfter = end;
        while (holdAt.load() <= end)
            std::this_thread::sleep_for (std::chrono::milliseconds (1));
    }

    std::atomic<tracktion::graph::PlayHead*> playHead{nullptr};
    std::atomic<std::int64_t> holdAt{never}; ///< hold after the block that reaches this sample; 0: after any block
    std::atomic<std::int64_t> heldAfter{-1}; ///< the end of the last block that was followed by a hold
    juce::AudioBuffer<float> samples;

    static constexpr auto never = std::numeric_limits<std::int64_t>::max();
};

struct Fixture
{
    vibe::test::TestEngine testEngine{vibe::AudioDeviceMode::nullRealtime};
    vibe::commands::CommandDispatcher dispatcher{testEngine.engine()};
    HoldingTap tap{sampleAt (16)};
    std::string track;

    Fixture()
    {
        run ("project.new", {{"tempoBpm", tempo}});
        track = run ("track.create", {{"kind", "midi"}}).at ("track").at ("id");
        const auto synth = run ("device.addInstrument", {{"trackId", track}}).at ("device").at ("id");
        run ("device.setParameter", {{"deviceId", synth}, {"parameterId", "ampEnvRelease"}, {"value", 5.0}});
        pumpMessageLoop (300); // the device-list update after start-up
    }

    ~Fixture()
    {
        tap.holdAt = HoldingTap::never;
        if (auto* device = testEngine.engineHost().nullAudioDevice())
            device->setOutputTap (nullptr);
    }

    Fixture (const Fixture&) = delete;
    Fixture& operator= (const Fixture&) = delete;

    json run (std::string_view method, const json& params = json::object())
    {
        const auto result = dispatcher.dispatch (method, params);
        INFO (std::string (method) << " " << params.dump() << " -> " << result.toJson().dump());
        REQUIRE (result.ok());
        edit().dispatchPendingUpdatesSynchronously(); // the new graph, if the command needs one
        return result.value();
    }

    tracktion::Edit& edit() { return dispatcher.context().project()->edit(); }

    /** The graph is built again, and nothing in it has changed. */
    void rebuild()
    {
        edit().restartPlayback();
        edit().dispatchPendingUpdatesSynchronously();
    }

    static json note (int pitch, double start, double end)
    {
        return {{"pitch", pitch}, {"start", start}, {"length", end - start}, {"velocity", 100}};
    }

    /** A 4-beat loop that begins at the start of the song, `offset` beats into the loop. */
    std::string loopedClip (const json& notes, double offset, double length)
    {
        const auto id = run ("clip.createMidi", {{"trackId", track}, {"start", 0}, {"length", 4}})
                            .at ("clip")
                            .at ("id")
                            .get<std::string>();
        run ("notes.add", {{"clipId", id}, {"notes", notes}});
        run ("clip.setLoop", {{"clipId", id}, {"enabled", true}});
        run ("clip.resize", {{"clipId", id}, {"length", length + offset}});
        if (offset > 0.0)
        {
            run ("clip.setStart", {{"clipId", id}, {"start", offset}});
            run ("clip.move", {{"clipId", id}, {"start", 0}});
        }
        return id;
    }

    /** Lets the audio thread go on up to `sample` and holds it there. */
    void holdAt (std::int64_t sample)
    {
        tap.holdAt = sample;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds (30);
        while (tap.heldAfter < sample && std::chrono::steady_clock::now() < deadline)
            pumpMessageLoop (2);
        REQUIRE (tap.heldAfter >= sample);
    }

    /** Builds the graph and starts the transport at the song start, both between two blocks. */
    void start()
    {
        auto& transport = edit().getTransport();
        transport.ensureContextAllocated();
        tap.playHead = transport.getCurrentPlaybackContext()->getNodePlayHead();
        REQUIRE (tap.playHead.load() != nullptr);
        testEngine.engineHost().nullAudioDevice()->setOutputTap (&tap);
        holdAt (0);
        run ("transport.play");
    }

    /** Plays to the end of the block that reaches `beat`. */
    void playTo (double beat) { holdAt (sampleAt (beat)); }

    /** Highest level played between two beats. */
    float level (double from, double to) const
    {
        return tap.samples.getMagnitude (sampleAt (from), sampleAt (to) - sampleAt (from));
    }

    /** Largest difference between what was played and an offline render of the project, up to `beat`. */
    float differenceFromRender (double beat)
    {
        vibe::RenderOptions options;
        options.sampleRate = sampleRate;
        options.bitDepth = 32;
        const auto file = testEngine.tempDir().file ("render.wav");
        const auto result = vibe::renderToWav (
            *dispatcher.context().project(),
            {tracktion::TimePosition(), tracktion::TimePosition::fromSeconds (beat * 60.0 / tempo)}, file, options);
        INFO (result.error);
        REQUIRE (result.ok);
        juce::WavAudioFormat wav;
        const std::unique_ptr<juce::AudioFormatReader> reader (
            wav.createReaderFor (file.createInputStream().release(), true));
        REQUIRE (reader != nullptr);
        juce::AudioBuffer<float> rendered (2, sampleAt (beat));
        REQUIRE (reader->lengthInSamples >= rendered.getNumSamples());
        REQUIRE (reader->read (&rendered, 0, rendered.getNumSamples(), 0, true, true));
        REQUIRE (rendered.getMagnitude (0, rendered.getNumSamples()) > audible);
        float largest = 0.0f;
        for (int ch = 0; ch < 2; ++ch)
            for (int i = 0; i < rendered.getNumSamples(); ++i)
                largest = std::max (largest, std::abs (rendered.getSample (ch, i) - tap.samples.getSample (ch, i)));
        return largest;
    }
};
} // namespace

TEST_CASE ("T-120 a left edge moved into a sounding note ends it", "[clip-loop][playback]")
{
    // At 4 the clip starts at the same place in the loop as before (0.5), one loop length later; at 4.25 it does not.
    const auto newStart = GENERATE (4.0, 4.25);
    const bool rebuiltAgain = GENERATE (false, true); // before the audio thread has seen the first new graph
    CAPTURE (newStart, rebuiltAgain);
    Fixture f;
    // Sounds from beat 0 to 1.5, 3.5 to 5.5 and 7.5 to 9.5.
    const auto id = f.loopedClip (json::array ({Fixture::note (60, 0, 2)}), 0.5, 12);
    f.start();
    f.playTo (5);
    f.run ("clip.setStart", {{"clipId", id}, {"start", newStart}});
    if (rebuiltAgain)
        f.rebuild();
    f.playTo (10);
    CHECK (f.level (3.6, 5.0) > audible);
    CHECK (f.level (5.2, 7.4) < silence);
    CHECK (f.level (7.6, 9.4) > audible); // the loop has come round to it
    CHECK (f.level (9.7, 10.0) < silence);
}

TEST_CASE ("T-120 a held note lasts to a cut that playback has not reached yet", "[clip-loop][split][playback]")
{
    // 206 samples after the start of a block of 256.
    constexpr double cut = 1.0625;
    const bool whilePlaying = GENERATE (false, true);
    const bool trim = GENERATE (false, true); // a gap where the note was, instead of the first part of the clip
    CAPTURE (whilePlaying, trim);
    Fixture f;
    const auto notes = json::array ({Fixture::note (60, 0.25, 3.5)});
    const auto id = f.loopedClip (notes, 0, 8);
    const auto edit = [&]
    {
        if (trim)
            f.run ("clip.setStart", {{"clipId", id}, {"start", cut}});
        else
            f.run ("clip.split", {{"clipId", id}, {"beat", cut}});
    };
    if (!whilePlaying)
    {
        f.edit().getTransport().ensureContextAllocated();
        edit();
    }
    f.start();
    if (whilePlaying)
    {
        f.playTo (trim ? 0.1 : 0.5);
        edit();
    }
    f.playTo (5);
    CHECK (f.differenceFromRender (5) < 1.0e-3f);
}

TEST_CASE ("T-120 building the graph again does not end a sounding note of a looped clip", "[clip-loop][playback]")
{
    // The clip starts at 0.5 in the loop: 60 begins before, is silent in the first pass and ends at beat 0.5. Then the
    // same pitch sounds to beat 2.5, and 67 across it.
    const auto rebuildAt = GENERATE (0.3, 1.0, 5.0);
    CAPTURE (rebuildAt);
    Fixture f;
    f.loopedClip (json::array ({Fixture::note (60, 0, 1), Fixture::note (60, 1, 3), Fixture::note (67, 0.5, 3.5)}), 0.5,
                  12);
    f.start();
    f.playTo (rebuildAt);
    f.run ("track.create", {{"kind", "audio"}});
    f.rebuild();
    f.playTo (8);
    CHECK (f.differenceFromRender (8) < 1.0e-3f);
}

TEST_CASE ("T-120 building the graph again does not end a live note of a pitch that the clip keeps silent",
           "[clip-loop][playback]")
{
    Fixture f;
    f.loopedClip (json::array ({Fixture::note (60, 0, 3.5)}), 0.5, 12); // silent up to beat 3.5
    f.start();
    f.playTo (0.5);
    f.run ("track.playNote", {{"trackId", f.track}, {"pitch", 60}, {"seconds", 20}});
    f.playTo (1.5);
    REQUIRE (f.level (1.0, 1.5) > audible);
    f.run ("track.create", {{"kind", "audio"}});
    f.rebuild();
    f.playTo (3);
    CHECK (f.level (2.0, 3.0) > audible);
}

TEST_CASE ("T-120 a left edge moved past an earlier note does not end a later one of the same pitch",
           "[clip-loop][playback]")
{
    Fixture f;
    const auto id = f.loopedClip (json::array ({Fixture::note (60, 0, 1), Fixture::note (60, 1, 3)}), 0, 12);
    f.start();
    f.playTo (1.5);
    f.run ("clip.setStart", {{"clipId", id}, {"start", 0.5}});
    f.playTo (4);
    CHECK (f.level (1.8, 2.9) > audible);
    for (double beat = 1.5; beat < 2.9; beat += 0.1)
        CHECK (f.level (beat, beat + 0.1) > audible);
    CHECK (f.level (3.2, 3.9) < silence);
}
