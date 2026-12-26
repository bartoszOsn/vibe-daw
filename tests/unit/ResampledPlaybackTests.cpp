// T-121: a file whose sample rate is not that of the device or render is played from its exact place in every audio
// block (cmake/patches/tracktion_ExactResampling.h). Unpatched, Tracktion rounded the place and the speed once per
// block: each block was shifted by up to a sample of the file, audible as jitter, and the same bar sounded different
// from another start.

#include "support/AudioFixtures.h"
#include "support/ResponsivenessRig.h"

#include "vibe/analysis/OfflineRender.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <span>
#include <string>
#include <utility>

namespace
{
/** What of a signal is not the sine of `frequency` that fits it best. */
struct Distortion
{
    double level = 0.0;    ///< amplitude of the fitted sine
    double residual = 0.0; ///< RMS of the rest, in dB relative to that of the sine
    double jitter = 0.0;   ///< largest shift of a block of 256 samples against the fitted sine, in samples
};

std::pair<double, double> fit (std::span<const float> x, double frequency, double rate, std::size_t first)
{
    double ss = 0, sc = 0, cc = 0, xs = 0, xc = 0;
    for (std::size_t i = 0; i < x.size(); ++i)
    {
        const double phase = juce::MathConstants<double>::twoPi * frequency * static_cast<double> (first + i) / rate;
        const double s = std::sin (phase), c = std::cos (phase), v = x[i];
        ss += s * s, sc += s * c, cc += c * c, xs += v * s, xc += v * c;
    }
    const double det = ss * cc - sc * sc;
    return {(xs * cc - xc * sc) / det, (xc * ss - xs * sc) / det};
}

Distortion measure (std::span<const float> x, double frequency, double rate)
{
    const auto [a, b] = fit (x, frequency, rate, 0);
    Distortion result;
    result.level = std::hypot (a, b);
    double rest = 0.0;
    for (std::size_t i = 0; i < x.size(); ++i)
    {
        const double phase = juce::MathConstants<double>::twoPi * frequency * static_cast<double> (i) / rate;
        rest += juce::square (static_cast<double> (x[i]) - a * std::sin (phase) - b * std::cos (phase));
    }
    result.residual =
        10.0 * std::log10 (rest / static_cast<double> (x.size()) / (result.level * result.level / 2.0) + 1.0e-20);
    constexpr std::size_t block = 256;
    for (std::size_t start = 0; start + block <= x.size(); start += block)
    {
        const auto [p, q] = fit (x.subspan (start, block), frequency, rate, start);
        const double shift = std::remainder (std::atan2 (q, p) - std::atan2 (b, a), juce::MathConstants<double>::twoPi);
        result.jitter =
            std::max (result.jitter, std::abs (shift) * rate / (juce::MathConstants<double>::twoPi * frequency));
    }
    return result;
}
} // namespace

TEST_CASE ("T-121 a file of another sample rate plays without jitter", "[resampling][realtime]")
{
    const auto fileRate = GENERATE (44100.0, 48000.0, 96000.0);
    constexpr double frequency = 1000.0;
    vibe::test::Rig rig; // plays at 48 kHz
    const auto file = rig.files.file ("sine.wav");
    REQUIRE (vibe::test::writeWav (file, vibe::test::sineBuffer (10.0, frequency, fileRate, 1), fileRate, 24));
    rig.run ("clip.importAudio",
             {{"trackId", rig.track ("audio")}, {"filePath", file.getFullPathName().toStdString()}, {"start", 0.0}});
    rig.play();
    rig.listener.keeping = true;
    REQUIRE (rig.pumpUntil ([&] { return rig.listener.kept.load() >= 4 * 48000; }));
    rig.listener.keeping = false;
    rig.run ("transport.stop");

    const auto result = measure (std::span (rig.listener.recorded).first (4 * 48000), frequency, 48000.0);
    CAPTURE (fileRate, result.level, result.residual, result.jitter);
    if (std::getenv ("VIBE_PRINT_MEASUREMENTS") != nullptr)
        WARN ("file " << fileRate << " Hz: residual " << result.residual << " dB, jitter " << result.jitter
                      << " samples");
    CHECK (result.level > 0.1);
    CHECK (result.residual < -80.0);
    CHECK (result.jitter < 0.01);
}

TEST_CASE ("T-121 a resampled file sounds the same in audio blocks of any size and from any start", "[resampling]")
{
    const auto fileRate = GENERATE (44100.0, 96000.0);
    CAPTURE (fileRate);
    vibe::test::TestEngine testEngine;
    vibe::commands::CommandDispatcher dispatcher (testEngine.engine());
    const auto run = [&] (std::string_view method, const nlohmann::json& params)
    {
        const auto result = dispatcher.dispatch (method, params);
        INFO (result.toJson().dump());
        REQUIRE (result.ok());
        vibe::test::pumpMessageLoop (20);
        return result.value();
    };
    juce::Random random (121);
    juce::AudioBuffer<float> noise (2, static_cast<int> (2.0 * fileRate));
    for (int ch = 0; ch < 2; ++ch)
        for (int i = 0; i < noise.getNumSamples(); ++i)
            noise.setSample (ch, i, random.nextFloat() - 0.5f);
    const auto file = testEngine.tempDir().file ("noise.wav");
    REQUIRE (vibe::test::writeWav (file, noise, fileRate, 24));
    run ("project.new", nlohmann::json::object());
    const auto track = run ("track.create", {{"kind", "audio"}}).at ("track").at ("id");
    run ("clip.importAudio", {{"trackId", track}, {"filePath", file.getFullPathName().toStdString()}, {"start", 0.37}});

    constexpr int end = 96000;
    const auto render = [&] (int from, int blockSize)
    {
        vibe::RenderOptions options;
        options.sampleRate = 48000.0;
        options.blockSize = blockSize;
        const auto target = testEngine.tempDir().file ("render.wav");
        const auto result = vibe::renderToWav (
            *dispatcher.context().project(),
            {tracktion::TimePosition::fromSamples (from, 48000.0), tracktion::TimePosition::fromSamples (end, 48000.0)},
            target, options);
        INFO (result.error);
        REQUIRE (result.ok);
        juce::AudioFormatManager formats;
        formats.registerBasicFormats();
        const std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (target));
        REQUIRE (reader != nullptr);
        REQUIRE (reader->lengthInSamples == end - from);
        juce::AudioBuffer<float> buffer (2, end - from);
        REQUIRE (reader->read (&buffer, 0, end - from, 0, true, true));
        return buffer;
    };
    const auto whole = render (0, 512);
    REQUIRE (whole.getMagnitude (0, end) > 0.3f);
    for (const auto& [from, blockSize] :
         {std::pair{0, 64}, std::pair{0, 480}, std::pair{20001, 512}, std::pair{33333, 128}})
    {
        CAPTURE (from, blockSize);
        const auto part = render (from, blockSize);
        float largest = 0.0f;
        // Tracktion fades in over 40 samples where playback starts inside a clip.
        for (int ch = 0; ch < 2; ++ch)
            for (int i = from == 0 ? 0 : 40; i < part.getNumSamples(); ++i)
                largest = std::max (largest, std::abs (part.getSample (ch, i) - whole.getSample (ch, from + i)));
        CHECK (largest < 1.0e-5f);
    }
}
