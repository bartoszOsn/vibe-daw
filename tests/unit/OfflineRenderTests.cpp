#include "support/TestEngine.h"
#include "vibe/analysis/OfflineRender.h"

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <cstdlib>
#include <memory>

namespace
{
/** An Edit with one empty audio track at the given tempo and 4/4. */
std::unique_ptr<tracktion::Edit> makeEmptyEdit (tracktion::Engine& engine, double bpm)
{
    auto edit = tracktion::Edit::createSingleTrackEdit (engine);
    edit->tempoSequence.getTempo (0)->setBpm (bpm);
    auto* timeSig = edit->tempoSequence.getTimeSig (0);
    timeSig->numerator = 4;
    timeSig->denominator = 4;
    return edit;
}

tracktion::TimeRange barsRange (const tracktion::Edit& edit, int numBars)
{
    const auto beats = tracktion::BeatPosition::fromBeats (numBars * 4.0);
    return {tracktion::TimePosition(), edit.tempoSequence.toTime (beats)};
}
} // namespace

TEST_CASE ("T-006 AC2 offline render of an empty 4-bar edit at 120 BPM is 8 s of silence", "[render][headless]")
{
    vibe::test::TestEngine testEngine;
    auto edit = makeEmptyEdit (testEngine.engine(), 120.0);

    const auto range = barsRange (*edit, 4);
    REQUIRE (std::abs (range.getLength().inSeconds() - 8.0) < 1.0e-9);

    const auto out = testEngine.tempDir().file ("empty-4-bars.wav");
    vibe::RenderOptions options; // defaults: 48 kHz, 32-bit float, stereo
    const auto result = vibe::renderToWav (*edit, range, out, options);

    INFO (result.error);
    REQUIRE (result.ok);
    REQUIRE (out.existsAsFile());

    // Read back independently of the render result.
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    const std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (out));
    REQUIRE (reader != nullptr);

    CHECK (juce::exactlyEqual (reader->sampleRate, options.sampleRate));
    CHECK (reader->numChannels == 2);
    CHECK (reader->bitsPerSample == 32);
    CHECK (reader->usesFloatingPointData);

    const auto expectedSamples = static_cast<juce::int64> (std::llround (8.0 * options.sampleRate));
    INFO ("length in samples: " << reader->lengthInSamples << ", expected " << expectedSamples);
    CHECK (std::llabs (reader->lengthInSamples - expectedSamples) <= 1);
    CHECK (result.numSamples == reader->lengthInSamples);

    juce::AudioBuffer<float> buffer (static_cast<int> (reader->numChannels),
                                     static_cast<int> (reader->lengthInSamples));
    REQUIRE (reader->read (&buffer, 0, static_cast<int> (reader->lengthInSamples), 0, true, true));

    juce::int64 nonZero = 0;
    for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
        for (int i = 0; i < buffer.getNumSamples(); ++i)
            if (!juce::exactlyEqual (buffer.getSample (ch, i), 0.0f))
                ++nonZero;

    CHECK (nonZero == 0);
}

TEST_CASE ("T-006 AC2 offline render length is exact for 44.1 kHz 24-bit", "[render][headless]")
{
    vibe::test::TestEngine testEngine;
    auto edit = makeEmptyEdit (testEngine.engine(), 120.0);

    vibe::RenderOptions options;
    options.sampleRate = 44100.0;
    options.bitDepth = 24;

    const auto out = testEngine.tempDir().file ("empty-4-bars-44k.wav");
    const auto result = vibe::renderToWav (*edit, barsRange (*edit, 4), out, options);

    INFO (result.error);
    REQUIRE (result.ok);
    CHECK (juce::exactlyEqual (result.sampleRate, 44100.0));
    CHECK (result.numChannels == 2);
    CHECK (std::llabs (result.numSamples - 352800) <= 1);
}

TEST_CASE ("T-006 offline render rejects invalid arguments without throwing", "[render][headless]")
{
    vibe::test::TestEngine testEngine;
    auto edit = makeEmptyEdit (testEngine.engine(), 120.0);
    const auto out = testEngine.tempDir().file ("invalid.wav");

    SECTION ("empty range")
    {
        const auto result = vibe::renderToWav (*edit, {}, out);
        CHECK_FALSE (result.ok);
        CHECK_FALSE (result.error.empty());
    }

    SECTION ("unsupported bit depth")
    {
        vibe::RenderOptions options;
        options.bitDepth = 12;
        const auto result = vibe::renderToWav (*edit, barsRange (*edit, 1), out, options);
        CHECK_FALSE (result.ok);
        CHECK_FALSE (result.error.empty());
    }

    SECTION ("destination is a directory")
    {
        const auto result = vibe::renderToWav (*edit, barsRange (*edit, 1), testEngine.tempDir().path());
        CHECK_FALSE (result.ok);
        CHECK_FALSE (result.error.empty());
    }

    CHECK_FALSE (out.existsAsFile());
}

TEST_CASE ("T-006 AC1 EngineHost constructs headlessly with settings in a temp folder", "[engine][headless]")
{
    vibe::test::TempDir settings;

    {
        const juce::ScopedJuceInitialiser_GUI juceInit;
        vibe::EngineHostOptions options;
        options.applicationName = "VibeDAWTests";
        options.settingsDirectory = settings.path();

        vibe::EngineHost host (options);
        CHECK (host.isHeadless());
        CHECK (host.engine().getPropertyStorage().getAppPrefsFolder() == settings.path());
        // No device was opened automatically.
        CHECK (host.engine().getDeviceManager().deviceManager.getCurrentAudioDevice() == nullptr);
    }
}
