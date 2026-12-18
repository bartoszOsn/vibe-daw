#include "support/GoldenCompare.h"
#include "support/TestEngine.h"
#include "vibe/analysis/OfflineRender.h"

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <cstdlib>
#include <limits>
#include <optional>
#include <string>

namespace
{
using vibe::test::compareAudioFiles;
using vibe::test::compareWithGolden;
using vibe::test::TempDir;
using vibe::test::writeWav;

/** Sets (or unsets, with std::nullopt) an environment variable and restores the previous value. */
class ScopedEnv final
{
public:
    ScopedEnv (const char* nameIn, const std::optional<std::string>& value)
        : name (nameIn)
    {
        if (const char* old = std::getenv (name)) // NOLINT(concurrency-mt-unsafe): single-threaded test
            previous = old;
        set (value);
    }

    ~ScopedEnv() { set (previous); }

    ScopedEnv (const ScopedEnv&) = delete;
    ScopedEnv& operator= (const ScopedEnv&) = delete;

private:
    void set (const std::optional<std::string>& value) const
    {
#if defined(_WIN32)
        _putenv_s (name, value ? value->c_str() : ""); // "" removes the variable on Windows
#else
        if (value)
            setenv (name, value->c_str(), 1); // NOLINT(concurrency-mt-unsafe)
        else
            unsetenv (name); // NOLINT(concurrency-mt-unsafe)
#endif
    }

    const char* name;
    std::optional<std::string> previous;
};

constexpr double testRate = 48000.0;

/** Deterministic test signal: a 440 Hz sine at -6 dBFS (amplitude 0.5), `gain` applied linearly. */
juce::AudioBuffer<float> makeSine (int numChannels, int numSamples, float gain = 1.0f)
{
    juce::AudioBuffer<float> buffer (numChannels, numSamples);
    for (int ch = 0; ch < numChannels; ++ch)
        for (int i = 0; i < numSamples; ++i)
            buffer.setSample (
                ch, i,
                gain * 0.5f *
                    static_cast<float> (std::sin (2.0 * juce::MathConstants<double>::pi * 440.0 * i / testRate)));
    return buffer;
}

juce::File writeSine (const TempDir& dir, const juce::String& name, int numChannels, int numSamples, float gain = 1.0f,
                      double sampleRate = testRate, int bitDepth = 32)
{
    const auto file = dir.file (name);
    REQUIRE (writeWav (file, makeSine (numChannels, numSamples, gain), sampleRate, bitDepth));
    return file;
}

const float plusOneDb = juce::Decibels::decibelsToGain (1.0f);
} // namespace

TEST_CASE ("T-013 AC1 identical files compare equal", "[golden]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    TempDir dir;
    const auto a = writeSine (dir, "a.wav", 2, 4800);
    const auto b = writeSine (dir, "b.wav", 2, 4800);

    const auto result = compareAudioFiles (a, b);
    INFO (result.summary);
    CHECK (result.equal);
    CHECK_FALSE (result.formatMismatch);
    CHECK (juce::exactlyEqual (result.maxAbsDiff, 0.0f));
    CHECK (std::isinf (result.rmsDiffDb));
    CHECK (result.rmsDiffDb < 0.0);

    // The same file against itself, and via the golden API.
    CHECK (compareAudioFiles (a, a).equal);
    const ScopedEnv noUpdate ("VIBE_UPDATE_GOLDENS", std::nullopt);
    const auto golden = compareWithGolden (a, "b.wav", {}, dir.path());
    INFO (golden.message);
    CHECK (golden.passed);
    CHECK_FALSE (golden.updated);
}

TEST_CASE ("T-013 AC1 a +1 dB gain change fails", "[golden]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    TempDir dir;
    const auto golden = writeSine (dir, "golden.wav", 1, 4800);
    const auto louder = writeSine (dir, "louder.wav", 1, 4800, plusOneDb);

    const auto result = compareAudioFiles (louder, golden);
    INFO (result.summary);
    CHECK_FALSE (result.equal);
    CHECK_FALSE (result.formatMismatch);
    // 0.5 * (10^(1/20) - 1) ~= 0.061 at the sine peak.
    CHECK (std::abs (result.maxAbsDiff - 0.5f * (plusOneDb - 1.0f)) < 1.0e-3f);
    CHECK (result.rmsDiffDb > -40.0);
    CHECK (result.rmsDiffDb < -20.0);
    CHECK (result.summary.find ("MISMATCH") != std::string::npos);
    CHECK (result.summary.find ("max abs diff") != std::string::npos);
    CHECK (result.summary.find ("RMS diff") != std::string::npos);

    const ScopedEnv noUpdate ("VIBE_UPDATE_GOLDENS", std::nullopt);
    const auto viaGolden = compareWithGolden (louder, "golden.wav", {}, dir.path());
    INFO (viaGolden.message);
    CHECK_FALSE (viaGolden.passed);
    CHECK_FALSE (viaGolden.updated);
    CHECK (viaGolden.message.find ("VIBE_UPDATE_GOLDENS=1") != std::string::npos);
}

TEST_CASE ("T-013 AC1 a single-sample change beyond tolerance fails and is located", "[golden]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    TempDir dir;
    auto buffer = makeSine (2, 4800);
    const auto golden = dir.file ("golden.wav");
    REQUIRE (writeWav (golden, buffer, testRate, 32));

    buffer.setSample (1, 1234, buffer.getSample (1, 1234) + 0.01f);
    const auto changed = dir.file ("changed.wav");
    REQUIRE (writeWav (changed, buffer, testRate, 32));

    const auto result = compareAudioFiles (changed, golden);
    INFO (result.summary);
    CHECK_FALSE (result.equal);
    CHECK (result.maxAbsDiffChannel == 1);
    CHECK (result.maxAbsDiffSample == 1234);
}

TEST_CASE ("T-013 AC1 differences within tolerance compare equal", "[golden]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    TempDir dir;
    const auto golden = writeSine (dir, "golden.wav", 1, 4800);
    // -0.0001 dB gain change: max diff ~5.8e-6, well below the default 1e-4 limit.
    const auto tiny = writeSine (dir, "tiny.wav", 1, 4800, juce::Decibels::decibelsToGain (-0.0001f));

    const auto result = compareAudioFiles (tiny, golden);
    INFO (result.summary);
    CHECK (result.equal);
    CHECK (result.maxAbsDiff > 0.0f);

    // ...but a tighter tolerance catches it.
    vibe::test::GoldenTolerance strict;
    strict.maxAbsSampleDiff = 1.0e-7f;
    CHECK_FALSE (compareAudioFiles (tiny, golden, strict).equal);
}

TEST_CASE ("T-013 AC1 length, sample-rate and channel mismatches fail", "[golden]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    TempDir dir;
    const auto golden = writeSine (dir, "golden.wav", 1, 4800);

    SECTION ("length")
    {
        const auto shorter = writeSine (dir, "shorter.wav", 1, 4799);
        const auto result = compareAudioFiles (shorter, golden);
        INFO (result.summary);
        CHECK_FALSE (result.equal);
        CHECK (result.formatMismatch);
        CHECK (result.summary.find ("length differs") != std::string::npos);
    }

    SECTION ("sample rate")
    {
        const auto other = writeSine (dir, "44k.wav", 1, 4800, 1.0f, 44100.0);
        const auto result = compareAudioFiles (other, golden);
        INFO (result.summary);
        CHECK_FALSE (result.equal);
        CHECK (result.formatMismatch);
        CHECK (result.summary.find ("sample rate differs") != std::string::npos);
    }

    SECTION ("channel count")
    {
        const auto stereo = writeSine (dir, "stereo.wav", 2, 4800);
        const auto result = compareAudioFiles (stereo, golden);
        INFO (result.summary);
        CHECK_FALSE (result.equal);
        CHECK (result.formatMismatch);
        CHECK (result.summary.find ("channel count differs") != std::string::npos);
    }

    SECTION ("unreadable file")
    {
        const auto missing = dir.file ("missing.wav");
        const auto result = compareAudioFiles (missing, golden);
        INFO (result.summary);
        CHECK_FALSE (result.equal);
        CHECK (result.formatMismatch);
    }
}

TEST_CASE ("T-013 AC2 a missing golden fails and is not created without VIBE_UPDATE_GOLDENS=1", "[golden]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    TempDir dir;
    const auto rendered = writeSine (dir, "rendered.wav", 1, 480);
    const auto goldens = dir.path().getChildFile ("goldens");

    for (const std::optional<std::string>& value :
         {std::optional<std::string>(), std::optional<std::string> ("0"), std::optional<std::string> ("true")})
    {
        const ScopedEnv env ("VIBE_UPDATE_GOLDENS", value);
        CHECK_FALSE (vibe::test::updateGoldensRequested());

        const auto result = compareWithGolden (rendered, "new.wav", {}, goldens);
        INFO (result.message);
        CHECK_FALSE (result.passed);
        CHECK_FALSE (result.updated);
        CHECK (result.message.find ("does not exist") != std::string::npos);
        CHECK (result.message.find ("VIBE_UPDATE_GOLDENS=1") != std::string::npos);
        CHECK_FALSE (goldens.getChildFile ("new.wav").exists());
    }
}

TEST_CASE ("T-013 AC2 VIBE_UPDATE_GOLDENS=1 records a missing golden", "[golden]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    TempDir dir;
    const auto rendered = writeSine (dir, "rendered.wav", 1, 480);
    const auto goldens = dir.path().getChildFile ("goldens");

    {
        const ScopedEnv update ("VIBE_UPDATE_GOLDENS", std::string ("1"));
        REQUIRE (vibe::test::updateGoldensRequested());
        const auto result = compareWithGolden (rendered, "new.wav", {}, goldens);
        INFO (result.message);
        CHECK (result.passed);
        CHECK (result.updated);
        CHECK (result.message.find ("created") != std::string::npos);
        REQUIRE (goldens.getChildFile ("new.wav").existsAsFile());
        CHECK (goldens.getChildFile ("new.wav").hasIdenticalContentTo (rendered));
    }

    // After the variable is gone the recorded golden is used normally.
    const ScopedEnv noUpdate ("VIBE_UPDATE_GOLDENS", std::nullopt);
    const auto again = compareWithGolden (rendered, "new.wav", {}, goldens);
    INFO (again.message);
    CHECK (again.passed);
    CHECK_FALSE (again.updated);
}

TEST_CASE ("T-013 AC2 a differing golden is overwritten only with VIBE_UPDATE_GOLDENS=1", "[golden]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    TempDir dir;
    const auto goldens = dir.path().getChildFile ("goldens");
    REQUIRE (goldens.createDirectory());
    const auto golden = goldens.getChildFile ("g.wav");
    REQUIRE (writeWav (golden, makeSine (1, 480), testRate, 32));
    const auto louder = writeSine (dir, "louder.wav", 1, 480, plusOneDb);
    // Bytes differ from the golden, but the samples are within tolerance (~6e-8 max diff).
    const auto matching = writeSine (dir, "matching.wav", 1, 480, juce::Decibels::decibelsToGain (-0.000001f));
    REQUIRE_FALSE (matching.hasIdenticalContentTo (golden));
    const auto original = dir.file ("original.wav");
    REQUIRE (golden.copyFileTo (original));

    {
        const ScopedEnv noUpdate ("VIBE_UPDATE_GOLDENS", std::nullopt);
        const auto result = compareWithGolden (louder, "g.wav", {}, goldens);
        CHECK_FALSE (result.passed);
        CHECK_FALSE (golden.hasIdenticalContentTo (louder));
    }

    const ScopedEnv update ("VIBE_UPDATE_GOLDENS", std::string ("1"));

    // A golden that already matches is left untouched.
    const auto same = compareWithGolden (matching, "g.wav", {}, goldens);
    INFO (same.message);
    CHECK (same.passed);
    CHECK_FALSE (same.updated);
    CHECK (golden.hasIdenticalContentTo (original));

    const auto result = compareWithGolden (louder, "g.wav", {}, goldens);
    INFO (result.message);
    CHECK (result.passed);
    CHECK (result.updated);
    CHECK (result.message.find ("overwrote") != std::string::npos);
    CHECK (golden.hasIdenticalContentTo (louder));
}

// End-to-end checks against goldens committed in tests/goldens/.

TEST_CASE ("T-013 golden: synthetic 440 Hz sine, mono 16-bit", "[golden]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    TempDir dir;
    const auto rendered = writeSine (dir, "sine.wav", 1, 960, 1.0f, testRate, 16);

    const auto result = compareWithGolden (rendered, "sine-440hz-mono-16bit.wav");
    if (result.updated)
        WARN (result.message);
    INFO (result.message);
    CHECK (result.passed);
}

TEST_CASE ("T-013 golden: offline render of an empty edit is silence", "[golden][render][headless]")
{
    vibe::test::TestEngine testEngine;
    auto edit = tracktion::Edit::createSingleTrackEdit (testEngine.engine());

    vibe::RenderOptions options;
    options.sampleRate = 48000.0;
    options.bitDepth = 16;
    const auto out = testEngine.tempDir().file ("empty-edit.wav");
    const tracktion::TimeRange range (tracktion::TimePosition(), tracktion::TimePosition::fromSeconds (0.05));
    const auto render = vibe::renderToWav (*edit, range, out, options);
    INFO (render.error);
    REQUIRE (render.ok);

    const auto result = compareWithGolden (out, "empty-edit-50ms-stereo-16bit.wav");
    if (result.updated)
        WARN (result.message);
    INFO (result.message);
    CHECK (result.passed);
}

namespace
{
/** Writes a float WAV of a sine with `value` injected at (channel, index). */
juce::File writeSineWithValue (const TempDir& dir, const juce::String& name, int channel, int index, float value)
{
    auto buffer = makeSine (2, 4800);
    buffer.setSample (channel, index, value);
    const auto file = dir.file (name);
    REQUIRE (writeWav (file, buffer, testRate, 32));
    return file;
}
} // namespace

TEST_CASE ("T-013 review a NaN sample in a float WAV is a located mismatch", "[golden]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    TempDir dir;
    const auto golden = writeSine (dir, "golden.wav", 2, 4800);
    const auto withNaN = writeSineWithValue (dir, "nan.wav", 1, 777, std::numeric_limits<float>::quiet_NaN());

    const auto result = compareAudioFiles (withNaN, golden);
    INFO (result.summary);
    CHECK_FALSE (result.equal);
    CHECK (result.nonFinite);
    CHECK (result.nonFiniteInRendered);
    CHECK (result.nonFiniteChannel == 1);
    CHECK (result.nonFiniteSample == 777);
    CHECK (result.summary.find ("non-finite") != std::string::npos);
    CHECK (result.summary.find ("sample 777") != std::string::npos);

    // NaN in the golden is a mismatch too, and NaN never matches NaN.
    const auto reversed = compareAudioFiles (golden, withNaN);
    CHECK_FALSE (reversed.equal);
    CHECK (reversed.nonFinite);
    CHECK_FALSE (reversed.nonFiniteInRendered);
    CHECK_FALSE (compareAudioFiles (withNaN, withNaN).equal);

    // An all-NaN render must not match anything.
    juce::AudioBuffer<float> allNaN (2, 4800);
    for (int ch = 0; ch < 2; ++ch)
        juce::FloatVectorOperations::fill (allNaN.getWritePointer (ch), std::numeric_limits<float>::quiet_NaN(), 4800);
    const auto allNaNFile = dir.file ("all-nan.wav");
    REQUIRE (writeWav (allNaNFile, allNaN, testRate, 32));
    const auto allResult = compareAudioFiles (allNaNFile, golden);
    CHECK_FALSE (allResult.equal);
    CHECK (allResult.nonFiniteSample == 0);
}

TEST_CASE ("T-013 review a +Inf sample in a float WAV is a located mismatch", "[golden]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    TempDir dir;
    const auto golden = writeSine (dir, "golden.wav", 2, 4800);
    const auto withInf = writeSineWithValue (dir, "inf.wav", 0, 4000, std::numeric_limits<float>::infinity());

    const auto result = compareAudioFiles (withInf, golden);
    INFO (result.summary);
    CHECK_FALSE (result.equal);
    CHECK (result.nonFinite);
    CHECK (result.nonFiniteInRendered);
    CHECK (result.nonFiniteChannel == 0);
    CHECK (result.nonFiniteSample == 4000);
    CHECK (result.summary.find ("sample 4000") != std::string::npos);
}

TEST_CASE ("T-013 review VIBE_UPDATE_GOLDENS=1 never records a render with NaN", "[golden]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    TempDir dir;
    const auto withNaN = writeSineWithValue (dir, "nan.wav", 0, 10, std::numeric_limits<float>::quiet_NaN());
    const auto goldenDir = dir.path().getChildFile ("goldens");

    const ScopedEnv update ("VIBE_UPDATE_GOLDENS", std::string ("1"));
    const auto result = compareWithGolden (withNaN, "new.wav", {}, goldenDir);
    INFO (result.message);
    CHECK_FALSE (result.passed);
    CHECK_FALSE (result.updated);
    CHECK_FALSE (goldenDir.getChildFile ("new.wav").exists());
}

TEST_CASE ("T-013 review golden names with path separators or .. are rejected", "[golden]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;
    TempDir dir;
    const auto rendered = writeSine (dir, "rendered.wav", 1, 480);
    const auto goldenDir = dir.path().getChildFile ("goldens");
    const ScopedEnv update ("VIBE_UPDATE_GOLDENS", std::string ("1"));

    for (const char* bad :
         {"../escape.wav", "..", ".", "", "sub/x.wav", "sub\\x.wav", "/tmp/abs.wav", "C:abs.wav", "a..b.wav"})
    {
        const auto result = compareWithGolden (rendered, bad, {}, goldenDir);
        INFO ("name: " << bad << " -> " << result.message);
        CHECK_FALSE (result.passed);
        CHECK_FALSE (result.updated);
        CHECK (result.message.find ("invalid golden name") != std::string::npos);
    }
    CHECK_FALSE (dir.file ("escape.wav").exists());
    CHECK_FALSE (goldenDir.exists());

    // A plain name still works.
    const auto ok = compareWithGolden (rendered, "plain-name.wav", {}, goldenDir);
    INFO (ok.message);
    CHECK (ok.passed);
    CHECK (ok.updated);
}
