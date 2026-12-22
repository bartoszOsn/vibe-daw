// T-062: spectrogram PNG (vibe::analysis::renderSpectrogram / encodeSpectrogramPng).

#include "vibe/analysis/Spectrogram.h"
#include "vibe/analysis/SpectrogramFft.h"

#include <juce_dsp/juce_dsp.h>
#include <juce_graphics/juce_graphics.h>

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <numbers>
#include <random>
#include <vector>

using vibe::analysis::renderSpectrogram;
using vibe::analysis::renderSpectrogramPng;
using vibe::analysis::RgbColour;
using vibe::analysis::sanitiseSpectrogramOptions;
using vibe::analysis::spectrogramColourMap;
using vibe::analysis::spectrogramFftSize;
using vibe::analysis::SpectrogramImage;
using vibe::analysis::spectrogramLayout;
using vibe::analysis::SpectrogramLayout;
using vibe::analysis::spectrogramNoDataColour;
using vibe::analysis::SpectrogramOptions;
using vibe::analysis::spectrogramRowFrequency;

namespace
{
constexpr double rate = 48000.0;

/** Exponential (log) sine sweep from f0 to f1 over `seconds`; instantaneous frequency f0 * (f1/f0)^(t/T). */
juce::AudioBuffer<float> logSweep (double f0, double f1, double seconds, double sampleRate, double amplitude = 0.5)
{
    const auto length = static_cast<int> (std::llround (seconds * sampleRate));
    juce::AudioBuffer<float> buffer (1, length);
    const auto k = std::log (f1 / f0);
    for (int n = 0; n < length; ++n)
    {
        const auto t = static_cast<double> (n) / sampleRate;
        const auto phase = 2.0 * std::numbers::pi * f0 * seconds / k * (std::exp (k * t / seconds) - 1.0);
        buffer.setSample (0, n, static_cast<float> (amplitude * std::sin (phase)));
    }
    return buffer;
}

double sweepFrequency (double f0, double f1, double seconds, double t)
{
    return f0 * std::pow (f1 / f0, t / seconds);
}

juce::AudioBuffer<float> sine (double frequency, double seconds, double sampleRate, double amplitude, int channels = 1)
{
    const auto length = static_cast<int> (std::llround (seconds * sampleRate));
    juce::AudioBuffer<float> buffer (channels, length);
    for (int n = 0; n < length; ++n)
    {
        const auto value = static_cast<float> (
            amplitude * std::sin (2.0 * std::numbers::pi * frequency * static_cast<double> (n) / sampleRate));
        for (int ch = 0; ch < channels; ++ch)
            buffer.setSample (ch, n, value);
    }
    return buffer;
}

/** A stereo demo signal: log sweep, a harmonic chord, clicks and decaying noise (seeded, platform independent). */
juce::AudioBuffer<float> demoSignal()
{
    const auto length = static_cast<int> (4.0 * rate);
    juce::AudioBuffer<float> buffer (2, length);
    buffer.clear();
    const auto sweep = logSweep (100.0, 10000.0, 2.0, rate, 0.5);
    for (int ch = 0; ch < 2; ++ch)
        buffer.copyFrom (ch, 0, sweep, 0, 0, sweep.getNumSamples());
    std::mt19937 rng (62);
    for (int n = static_cast<int> (2.0 * rate); n < length; ++n)
    {
        const auto t = static_cast<double> (n) / rate - 2.0;
        double chord = 0.0;
        for (const auto f : {110.0, 277.18, 329.63})
            for (int h = 1; h <= 6; ++h)
                chord += 0.12 / h * std::sin (2.0 * std::numbers::pi * f * h * t);
        const auto unit = static_cast<double> (rng()) / static_cast<double> (std::mt19937::max());
        const auto noise = (2.0 * unit - 1.0) * (t >= 1.0 ? 0.3 * std::exp (-3.0 * (t - 1.0)) : 0.0);
        const auto click = std::fmod (t, 0.25) < 0.002 ? 0.8 : 0.0;
        buffer.setSample (0, n, static_cast<float> (chord + noise + click));
        buffer.setSample (1, n, static_cast<float> (chord * 0.7 + noise + click));
    }
    return buffer;
}

juce::Image decodePng (const juce::MemoryBlock& png)
{
    return juce::ImageFileFormat::loadFrom (png.getData(), png.getSize());
}

/** Inverse of the colour map: index of the nearest colour-map entry (0 = floor, 255 = ceiling). */
int colourIndexOf (juce::Colour colour)
{
    const auto& map = spectrogramColourMap();
    int best = 0;
    int bestDistance = std::numeric_limits<int>::max();
    for (int i = 0; i < static_cast<int> (map.size()); ++i)
    {
        const auto& c = map[static_cast<std::size_t> (i)];
        const auto dr = static_cast<int> (colour.getRed()) - c[0];
        const auto dg = static_cast<int> (colour.getGreen()) - c[1];
        const auto db = static_cast<int> (colour.getBlue()) - c[2];
        const auto distance = dr * dr + dg * dg + db * db;
        if (distance <= bestDistance) // ties: the brighter entry
        {
            best = i;
            bestDistance = distance;
        }
    }
    return best;
}

int colourIndexOf (RgbColour c)
{
    return colourIndexOf (juce::Colour (c[0], c[1], c[2]));
}

/** Centre (mean) of the rows holding the largest colour index in plot column `column`. */
double brightestRow (const juce::Image& image, const SpectrogramLayout& layout, int column)
{
    int bestIndex = -1;
    double rowSum = 0.0;
    int count = 0;
    for (int row = 0; row < layout.plotHeight; ++row)
    {
        const auto index = colourIndexOf (image.getPixelAt (layout.plotX + column, layout.plotY + row));
        if (index > bestIndex)
        {
            bestIndex = index;
            rowSum = 0.0;
            count = 0;
        }
        if (index == bestIndex)
        {
            rowSum += row;
            ++count;
        }
    }
    return rowSum / count;
}

/** Frequency of a (fractional) plot row, interpolated on the log axis. */
double rowFrequency (const SpectrogramLayout& layout, double row)
{
    const auto lower = static_cast<int> (std::floor (row));
    const auto f0 = spectrogramRowFrequency (layout, lower);
    const auto f1 = spectrogramRowFrequency (layout, lower + 1);
    return f0 * std::pow (f1 / f0, row - lower);
}

bool isColour (RgbColour c, RgbColour expected)
{
    return c == expected;
}

int plotColourIndex (const SpectrogramImage& image, int column, int row)
{
    return colourIndexOf (image.pixel (image.layout.plotX + column, image.layout.plotY + row));
}

/** Plot row whose centre frequency is nearest to `hz`. */
int rowFor (const SpectrogramLayout& layout, double hz)
{
    int best = 0;
    for (int row = 0; row < layout.plotHeight; ++row)
        if (std::abs (std::log (spectrogramRowFrequency (layout, row) / hz)) <
            std::abs (std::log (spectrogramRowFrequency (layout, best) / hz)))
            best = row;
    return best;
}

int maxIndexInColumn (const SpectrogramImage& image, int column)
{
    int best = 0;
    for (int row = 0; row < image.layout.plotHeight; ++row)
        best = std::max (best, plotColourIndex (image, column, row));
    return best;
}
} // namespace

TEST_CASE ("T-062 AC1 log sweep 100 Hz to 10 kHz: brightest row in every column follows the frequency (1/6 octave)",
           "[spectrogram]")
{
    for (const auto sampleRate : {48000.0, 44100.0})
    {
        CAPTURE (sampleRate);
        constexpr double seconds = 2.0;
        const auto sweep = logSweep (100.0, 10000.0, seconds, sampleRate);
        const auto png = renderSpectrogramPng (sweep, sampleRate);
        const auto image = decodePng (png);
        REQUIRE (image.isValid());
        REQUIRE (image.getWidth() == 1024);
        REQUIRE (image.getHeight() == 512);

        const auto layout = spectrogramLayout (1024, 512);
        REQUIRE (layout.plotWidth > 800);
        REQUIRE (layout.plotHeight > 400);
        double worstOctaves = 0.0;
        for (int column = 0; column < layout.plotWidth; ++column)
        {
            const auto t = (static_cast<double> (column) + 0.5) / static_cast<double> (layout.plotWidth) * seconds;
            const auto expected = sweepFrequency (100.0, 10000.0, seconds, t);
            const auto measured = rowFrequency (layout, brightestRow (image, layout, column));
            const auto octaves = std::abs (std::log2 (measured / expected));
            worstOctaves = std::max (worstOctaves, octaves);
            if (octaves > 1.0 / 6.0)
            {
                CAPTURE (column, t, expected, measured);
                FAIL ("brightest row is more than 1/6 octave off");
            }
        }
        INFO ("worst deviation " << worstOctaves << " octaves");
        CHECK (worstOctaves <= 1.0 / 6.0);
    }
}

TEST_CASE ("T-062 AC2 two renders of the same input produce byte-identical PNGs", "[spectrogram]")
{
    const auto signal = demoSignal();
    const auto first = renderSpectrogramPng (signal, rate);
    const auto second = renderSpectrogramPng (signal, rate);
    REQUIRE (first.getSize() > 8);
    const std::array<std::uint8_t, 8> signature{0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
    REQUIRE (std::memcmp (first.getData(), signature.data(), signature.size()) == 0);
    CHECK (first == second);

    // Also across separately built inputs and a non-default size.
    const SpectrogramOptions small{.width = 640, .height = 320};
    CHECK (renderSpectrogramPng (demoSignal(), rate, small) == renderSpectrogramPng (signal, rate, small));
}

TEST_CASE ("T-062 AC3 spectrogram renders without a display and writes the sample image", "[spectrogram]")
{
    // ctest runs this test a second time as "T-062 AC3 spectrogram headless (DISPLAY unset)" with DISPLAY and
    // WAYLAND_DISPLAY removed and VIBE_REQUIRE_NO_DISPLAY=1, and stores the sample PNG under the build folder.
    if (const auto* required = std::getenv ("VIBE_REQUIRE_NO_DISPLAY"); required != nullptr)
    {
        CHECK (std::getenv ("DISPLAY") == nullptr);
        CHECK (std::getenv ("WAYLAND_DISPLAY") == nullptr);
    }

    const auto png = renderSpectrogramPng (demoSignal(), rate);
    const auto image = decodePng (png);
    REQUIRE (image.isValid());
    CHECK (image.getWidth() == 1024);
    CHECK (image.getHeight() == 512);
    // The default 1024x512 image stays far below the 1 MB MCP cap planned for T-066.
    CHECK (png.getSize() < 1024 * 1024);

    if (const auto* dir = std::getenv ("VIBE_SPECTROGRAM_SAMPLE_DIR"); dir != nullptr)
    {
        const juce::File folder (juce::String::fromUTF8 (dir));
        REQUIRE (folder.createDirectory());
        const auto file = folder.getChildFile ("spectrogram-sample.png");
        REQUIRE (file.replaceWithData (png.getData(), png.getSize()));
        std::printf ("T-062 sample spectrogram (%d bytes): %s\n", static_cast<int> (png.getSize()),
                     file.getFullPathName().toRawUTF8());
    }
}

TEST_CASE ("T-062 layout: default 1024x512 with labelled margins; sizes are clamped", "[spectrogram]")
{
    const auto layout = spectrogramLayout (1024, 512);
    CHECK (layout.width == 1024);
    CHECK (layout.height == 512);
    CHECK (layout.scale == 2);
    CHECK (layout.plotX > 0);
    CHECK (layout.plotY > 0);
    CHECK (layout.plotX + layout.plotWidth < layout.colourBarX);
    CHECK (layout.colourBarX + layout.colourBarWidth < layout.width);
    CHECK (layout.plotY + layout.plotHeight < layout.height);

    // Row centres run from 20 kHz (top) down to 20 Hz (bottom), half a row inside the edges.
    CHECK (spectrogramRowFrequency (layout, 0) < 20000.0);
    CHECK (spectrogramRowFrequency (layout, 0) > 19000.0);
    CHECK (spectrogramRowFrequency (layout, layout.plotHeight - 1) > 20.0);
    CHECK (spectrogramRowFrequency (layout, layout.plotHeight - 1) < 21.0);

    const auto tiny = spectrogramLayout (10, 10);
    CHECK (tiny.width == vibe::analysis::spectrogramMinWidth);
    CHECK (tiny.height == vibe::analysis::spectrogramMinHeight);
    CHECK (tiny.plotWidth > 0);
    CHECK (tiny.plotHeight > 0);
    const auto huge = spectrogramLayout (100000, 100000);
    CHECK (huge.width == vibe::analysis::spectrogramMaxSize);
    CHECK (huge.scale == 4);

    CHECK (spectrogramFftSize (44100.0) == 4096);
    CHECK (spectrogramFftSize (48000.0) == 4096);
    CHECK (spectrogramFftSize (96000.0) == 8192);
    CHECK (spectrogramFftSize (192000.0) == 16384);
}

TEST_CASE ("T-062 labels are drawn in the margins, never over the plot", "[spectrogram]")
{
    const auto image = renderSpectrogram (juce::AudioBuffer<float> (1, 0), rate);
    const auto& layout = image.layout;
    const auto background = image.pixel (0, 0);
    auto countDifferent = [&] (int x0, int y0, int x1, int y1)
    {
        int count = 0;
        for (int y = y0; y < y1; ++y)
            for (int x = x0; x < x1; ++x)
                count += image.pixel (x, y) != background ? 1 : 0;
        return count;
    };
    CHECK (countDifferent (0, 0, layout.plotX, layout.height) > 100);                               // frequency labels
    CHECK (countDifferent (0, layout.plotY + layout.plotHeight, layout.width, layout.height) > 20); // time label
    CHECK (countDifferent (layout.colourBarX + layout.colourBarWidth, 0, layout.width, layout.height) > 100);

    // The empty input's plot is silent (colour 0) everywhere.
    for (int row = 0; row < layout.plotHeight; ++row)
        for (int column = 0; column < layout.plotWidth; ++column)
            REQUIRE (isColour (image.pixel (layout.plotX + column, layout.plotY + row), spectrogramColourMap()[0]));
}

TEST_CASE ("T-062 dB scale: a full-scale sine reads about 0 dBFS, -20 dBFS sine about -20 dB", "[spectrogram]")
{
    // 1500 Hz is not on a bin centre at 4096/48 kHz; Hann scalloping costs at most 1.42 dB.
    const auto layout = spectrogramLayout (1024, 512);
    const auto column = layout.plotWidth / 2;
    const auto loud = renderSpectrogram (sine (1500.0, 1.0, rate, 1.0), rate);
    const auto quiet = renderSpectrogram (sine (1500.0, 1.0, rate, 0.1), rate);
    const auto dbPerIndex = 100.0 / 255.0;
    const auto loudDb = -100.0 + maxIndexInColumn (loud, column) * dbPerIndex;
    const auto quietDb = -100.0 + maxIndexInColumn (quiet, column) * dbPerIndex;
    CHECK (loudDb <= 0.5);
    CHECK (loudDb >= -2.0);
    CHECK (quietDb == Catch::Approx (loudDb - 20.0).margin (1.0));
    // The peak sits on the 1500 Hz row.
    CHECK (plotColourIndex (loud, column, rowFor (layout, 1500.0)) == maxIndexInColumn (loud, column));

    // A custom dB range changes the mapping: with -40..0, -20 dBFS is about mid-scale.
    const SpectrogramOptions narrow{.floorDb = -40.0, .ceilingDb = 0.0};
    const auto mid = renderSpectrogram (sine (1500.0, 1.0, rate, 0.1), rate, narrow);
    CHECK (-40.0 + maxIndexInColumn (mid, column) * 40.0 / 255.0 == Catch::Approx (quietDb).margin (1.0));
}

TEST_CASE ("T-062 silence, NaN and channel handling", "[spectrogram]")
{
    juce::AudioBuffer<float> silence (2, static_cast<int> (rate));
    silence.clear();
    const auto silent = renderSpectrogram (silence, rate);
    CHECK (maxIndexInColumn (silent, 10) == 0);
    CHECK (maxIndexInColumn (silent, silent.layout.plotWidth - 1) == 0);

    // Non-finite samples count as silence.
    auto broken = silence;
    for (int n = 0; n < broken.getNumSamples(); n += 7)
        broken.setSample (0, n, std::numeric_limits<float>::quiet_NaN());
    broken.setSample (1, 100, std::numeric_limits<float>::infinity());
    CHECK (renderSpectrogram (broken, rate).rgb == silent.rgb);

    // Channels: average power, so out-of-phase channels do not cancel and match the mono render.
    const auto mono = renderSpectrogram (sine (1000.0, 1.0, rate, 0.5), rate);
    auto antiphase = sine (1000.0, 1.0, rate, 0.5, 2);
    antiphase.applyGain (1, 0, antiphase.getNumSamples(), -1.0f);
    CHECK (renderSpectrogram (antiphase, rate).rgb == mono.rgb);

    // A silent second channel halves the power (-3 dB, about 8 colour steps on the default 100 dB scale).
    auto oneSided = sine (1000.0, 1.0, rate, 0.5, 2);
    oneSided.clear (1, 0, oneSided.getNumSamples());
    const auto column = mono.layout.plotWidth / 2;
    const auto drop = maxIndexInColumn (mono, column) - maxIndexInColumn (renderSpectrogram (oneSided, rate), column);
    CHECK (drop >= 6);
    CHECK (drop <= 10);

    // A null channel pointer counts as a silent channel.
    const std::vector<const float*> withNull{oneSided.getReadPointer (0), nullptr};
    CHECK (renderSpectrogram (withNull, oneSided.getNumSamples(), rate).rgb == renderSpectrogram (oneSided, rate).rgb);
}

TEST_CASE ("T-062 rows above Nyquist are painted as no data; invalid sample rate", "[spectrogram]")
{
    const auto lowRate = 22050.0;
    const auto image = renderSpectrogram (sine (1000.0, 1.0, lowRate, 0.5), lowRate);
    const auto& layout = image.layout;
    const auto nyquistRow = rowFor (layout, lowRate / 2.0);
    const auto column = layout.plotWidth / 2;
    CHECK (isColour (image.pixel (layout.plotX + column, layout.plotY), spectrogramNoDataColour)); // 20 kHz
    CHECK (isColour (image.pixel (layout.plotX + column, layout.plotY + nyquistRow - 2), spectrogramNoDataColour));
    CHECK_FALSE (
        isColour (image.pixel (layout.plotX + column, layout.plotY + nyquistRow + 2), spectrogramNoDataColour));
    CHECK (plotColourIndex (image, column, rowFor (layout, 1000.0)) > 200);
    // The no-data grey is not a colour-map colour.
    for (const auto& c : spectrogramColourMap())
        CHECK_FALSE (c == spectrogramNoDataColour);

    const auto invalid = renderSpectrogram (sine (1000.0, 0.1, rate, 0.5), 0.0);
    CHECK (invalid.fftSize == 0);
    CHECK (isColour (invalid.pixel (invalid.layout.plotX + 5, invalid.layout.plotY + 5), spectrogramNoDataColour));
}

TEST_CASE ("T-062 short input and long input: every sample is analysed", "[spectrogram]")
{
    // 100 samples (much shorter than the FFT): still visible.
    const auto shortSine = sine (2000.0, 100.0 / rate, rate, 0.5);
    const auto shortImage = renderSpectrogram (shortSine, rate);
    CHECK (shortImage.durationSeconds == Catch::Approx (100.0 / rate));
    int brightest = 0;
    for (int column = 0; column < shortImage.layout.plotWidth; ++column)
        brightest = std::max (brightest, maxIndexInColumn (shortImage, column));
    CHECK (brightest > 100);

    // 60 s with a single 20 ms 3 kHz burst in the middle: columns span ~3200 samples, so a column averages several
    // frames and the burst still shows up in its column (no material skipped between frames).
    juce::AudioBuffer<float> longSignal (1, static_cast<int> (60.0 * rate));
    longSignal.clear();
    const auto burst = sine (3000.0, 0.02, rate, 0.5);
    const auto burstStart = static_cast<int> (31.3 * rate);
    longSignal.copyFrom (0, burstStart, burst, 0, 0, burst.getNumSamples());
    const auto longImage = renderSpectrogram (longSignal, rate);
    const auto& layout = longImage.layout;
    const auto burstColumn = static_cast<int> ((31.31 / 60.0) * layout.plotWidth);
    const auto burstRow = rowFor (layout, 3000.0);
    CHECK (plotColourIndex (longImage, burstColumn, burstRow) > 150);
    CHECK (plotColourIndex (longImage, burstColumn - 20, burstRow) == 0);
    CHECK (plotColourIndex (longImage, burstColumn + 20, burstRow) == 0);
}

TEST_CASE ("T-062 options are sanitised: dB scale and start time are clamped, non-finite values use defaults",
           "[spectrogram]")
{
    constexpr auto nan = std::numeric_limits<double>::quiet_NaN();
    constexpr auto inf = std::numeric_limits<double>::infinity();
    const auto check = [] (SpectrogramOptions options, double floorDb, double ceilingDb, double startSeconds)
    {
        const auto scale = sanitiseSpectrogramOptions (options);
        CHECK (scale.floorDb == Catch::Approx (floorDb));
        CHECK (scale.ceilingDb == Catch::Approx (ceilingDb));
        CHECK (scale.startSeconds == Catch::Approx (startSeconds));
    };
    check ({}, -100.0, 0.0, 0.0);
    check ({.floorDb = -60.0, .ceilingDb = 6.0, .startSeconds = 12.5}, -60.0, 6.0, 12.5);
    check ({.floorDb = -1e30, .ceilingDb = 1e30}, -240.0, 60.0, 0.0);   // clamped, then range capped at 300 dB
    check ({.floorDb = -1e30, .ceilingDb = -10.0}, -300.0, -10.0, 0.0); // range 290 dB is accepted
    check ({.floorDb = -400.0, .ceilingDb = -350.0}, -100.0, 0.0, 0.0); // both clamp to -300: empty range
    check ({.floorDb = -10.0, .ceilingDb = -9.5}, -100.0, 0.0, 0.0);    // below the 1 dB minimum range
    check ({.floorDb = 0.0, .ceilingDb = -10.0}, -100.0, 0.0, 0.0);     // ceiling below floor
    check ({.floorDb = nan, .ceilingDb = -10.0}, -100.0, 0.0, 0.0);
    check ({.floorDb = -50.0, .ceilingDb = inf}, -100.0, 0.0, 0.0);
    check ({.startSeconds = 1e300}, -100.0, 0.0, 1e7);
    check ({.startSeconds = -5.0}, -100.0, 0.0, 0.0);
    check ({.startSeconds = nan}, -100.0, 0.0, 0.0);
    check ({.startSeconds = -inf}, -100.0, 0.0, 0.0);
}

TEST_CASE ("T-062 extreme options and sample rates return quickly with a valid PNG", "[spectrogram]")
{
    constexpr auto nan = std::numeric_limits<double>::quiet_NaN();
    constexpr auto inf = std::numeric_limits<double>::infinity();
    const auto signal = sine (1000.0, 0.1, rate, 0.5);
    const juce::AudioBuffer<float> empty (1, 0);

    struct Case
    {
        SpectrogramOptions options;
        double sampleRate;
        bool withSignal = true;
    };
    const std::array cases{
        Case{{.floorDb = -1e30, .ceilingDb = 1e30, .startSeconds = 1e300}, rate},
        Case{{.floorDb = -1e11, .ceilingDb = 0.0, .startSeconds = 9.3e18}, rate},
        Case{{.floorDb = nan, .ceilingDb = nan, .startSeconds = nan}, rate},
        Case{{.width = -1, .height = 1 << 30, .floorDb = -inf, .ceilingDb = inf, .startSeconds = inf}, rate},
        Case{{.floorDb = -1e30, .ceilingDb = 1e30, .startSeconds = 1e300}, 1e-300}, // huge duration
        // Tiny duration. Empty input only: above 96 kHz every column costs a 16384-point FFT for any non-empty input,
        // which is the normal cost of high sample rates and not what this test measures.
        Case{{.floorDb = -1e30, .ceilingDb = 1e30, .startSeconds = 1e300}, 1e300, false},
    };
    for (const auto& c : cases)
        for (const auto* input : {&signal, &empty})
        {
            if (input == &signal && !c.withSignal)
                continue;
            const auto started = std::chrono::steady_clock::now();
            const auto image = renderSpectrogram (*input, c.sampleRate, c.options);
            const auto png = vibe::analysis::encodeSpectrogramPng (image);
            const auto elapsed = std::chrono::duration<double> (std::chrono::steady_clock::now() - started).count();
            INFO ("sampleRate " << c.sampleRate << " width " << c.options.width << " height " << c.options.height
                                << " samples " << input->getNumSamples() << " took " << elapsed << " s");
            CHECK (elapsed < 2.0);
            REQUIRE (png.getSize() > 8);
            const auto decoded = juce::ImageFileFormat::loadFrom (png.getData(), png.getSize());
            REQUIRE (decoded.isValid());
            CHECK (decoded.getWidth() == image.layout.width);
            CHECK (decoded.getHeight() == image.layout.height);
        }
}

TEST_CASE ("T-109 SpectrogramFft gives the same bins as juce::dsp::FFT", "[spectrogram]")
{
    std::mt19937 rng (109);
    std::uniform_real_distribution<float> distribution (-1.0f, 1.0f);
    for (const auto order : {1, 2, 3, 4, 5, 10, 12, 13, 14})
    {
        INFO ("order " << order);
        const auto size = std::size_t{1} << order;
        std::vector<float> input (2 * size, 0.0f);
        for (std::size_t i = 0; i < size; ++i)
            input[i] = distribution (rng);
        auto expected = input;
        juce::dsp::FFT (order).performRealOnlyForwardTransform (expected.data(), true);
        auto actual = input;
        vibe::analysis::SpectrogramFft fft (order);
        REQUIRE (fft.size() == static_cast<int> (size));
        fft.performRealOnlyForwardTransform (actual.data());
        // Bins 0..size/2 are the ones the spectrogram reads (and the ones JUCE guarantees with ignoreNegativeFreqs).
        const auto bins = size / 2 + 1;
#if JUCE_MAC || JUCE_IOS
        // JUCE uses vDSP here, a different algorithm: compare with a tolerance, relative (bins of the larger
        // transforms reach a few hundred) or absolute (bins near zero).
        for (std::size_t i = 0; i < 2 * bins; ++i)
            CHECK (actual[i] == Catch::Approx (expected[i]).epsilon (1e-5).margin (1e-3));
#else
        // The portable JUCE engine: the same arithmetic in the same order, so the bits match.
        CHECK (std::memcmp (actual.data(), expected.data(), 2 * bins * sizeof (float)) == 0);
#endif
    }
}

namespace
{
std::uint64_t fnv1a (const void* data, std::size_t size)
{
    std::uint64_t hash = 14695981039346656037ull;
    const auto* bytes = static_cast<const std::uint8_t*> (data);
    for (std::size_t i = 0; i < size; ++i)
        hash = (hash ^ bytes[i]) * 1099511628211ull;
    return hash;
}
} // namespace

// T-109: timing and output fingerprint of the T-062 cases (plus typical renders). Hidden: run it by hand with
// `vibe-tests "[spectrogram-benchmark]"`. The hashes show that an optimisation leaves the pixels and the PNG unchanged.
TEST_CASE ("T-109 spectrogram render timings and output hashes", "[.][spectrogram-benchmark]")
{
    constexpr auto nan = std::numeric_limits<double>::quiet_NaN();
    constexpr auto inf = std::numeric_limits<double>::infinity();
    const auto signal = sine (1000.0, 0.1, rate, 0.5);
    const juce::AudioBuffer<float> empty (1, 0);
    const auto demo = demoSignal();
    const auto sweep96k = logSweep (50.0, 40000.0, 1.0, 96000.0);
    const auto sine192k = sine (1000.0, 0.1, 192000.0, 0.5);

    struct Case
    {
        const char* name;
        SpectrogramOptions options;
        double sampleRate;
        const juce::AudioBuffer<float>* input;
    };
    const std::array cases{
        Case{"T-062 case 1 signal", {.floorDb = -1e30, .ceilingDb = 1e30, .startSeconds = 1e300}, rate, &signal},
        Case{"T-062 case 1 empty", {.floorDb = -1e30, .ceilingDb = 1e30, .startSeconds = 1e300}, rate, &empty},
        Case{"T-062 case 2 signal", {.floorDb = -1e11, .ceilingDb = 0.0, .startSeconds = 9.3e18}, rate, &signal},
        Case{"T-062 case 2 empty", {.floorDb = -1e11, .ceilingDb = 0.0, .startSeconds = 9.3e18}, rate, &empty},
        Case{"T-062 case 3 signal", {.floorDb = nan, .ceilingDb = nan, .startSeconds = nan}, rate, &signal},
        Case{"T-062 case 3 empty", {.floorDb = nan, .ceilingDb = nan, .startSeconds = nan}, rate, &empty},
        Case{"T-062 case 4 signal",
             {.width = -1, .height = 1 << 30, .floorDb = -inf, .ceilingDb = inf, .startSeconds = inf},
             rate,
             &signal},
        Case{"T-062 case 4 empty",
             {.width = -1, .height = 1 << 30, .floorDb = -inf, .ceilingDb = inf, .startSeconds = inf},
             rate,
             &empty},
        Case{"T-062 case 5 signal", {.floorDb = -1e30, .ceilingDb = 1e30, .startSeconds = 1e300}, 1e-300, &signal},
        Case{"T-062 case 5 empty", {.floorDb = -1e30, .ceilingDb = 1e30, .startSeconds = 1e300}, 1e-300, &empty},
        Case{"T-062 case 6 empty", {.floorDb = -1e30, .ceilingDb = 1e30, .startSeconds = 1e300}, 1e300, &empty},
        Case{"demo 4 s stereo 48 kHz", {}, rate, &demo},
        Case{"sweep 1 s 96 kHz", {}, 96000.0, &sweep96k},
        Case{"sine 0.1 s 192 kHz", {}, 192000.0, &sine192k},
    };
    for (const auto& c : cases)
    {
        const auto started = std::chrono::steady_clock::now();
        const auto image = renderSpectrogram (*c.input, c.sampleRate, c.options);
        const auto rendered = std::chrono::steady_clock::now();
        const auto png = vibe::analysis::encodeSpectrogramPng (image);
        const auto encoded = std::chrono::steady_clock::now();
        const auto renderSeconds = std::chrono::duration<double> (rendered - started).count();
        const auto encodeSeconds = std::chrono::duration<double> (encoded - rendered).count();
        std::printf ("%-24s %4dx%-4d render %.3f s encode %.3f s total %.3f s pixels %016llx png %016llx\n", c.name,
                     image.layout.width, image.layout.height, renderSeconds, encodeSeconds,
                     renderSeconds + encodeSeconds,
                     static_cast<unsigned long long> (fnv1a (image.rgb.data(), image.rgb.size())),
                     static_cast<unsigned long long> (fnv1a (png.getData(), png.getSize())));
        CHECK (png.getSize() > 8);
    }
}
