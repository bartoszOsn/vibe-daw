#include "vibe/analysis/Spectrogram.h"
#include "vibe/analysis/SpectrogramFft.h"

#include <juce_graphics/juce_graphics.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <numbers>
#include <string>
#include <string_view>

namespace vibe::analysis
{
namespace
{
constexpr RgbColour backgroundColour{20, 20, 20};
constexpr RgbColour textColour{200, 200, 200};

// ---------------------------------------------------------------------------------------------------------------
// Built-in 5x7 bitmap font (drawn for this project, GPLv3 like the rest of the code). Only the characters the labels
// need. Each glyph is 7 rows from the top; bit 4 is the leftmost dot. Glyphs advance 6 dots (one dot of spacing).
// A bitmap font keeps the output identical on every machine and needs no system font (none is guaranteed on a
// headless CI runner).
struct Glyph
{
    char character;
    std::array<std::uint8_t, 7> rows;
};

constexpr std::array<Glyph, 20> font{{
    {'0', {0b01110, 0b10001, 0b10011, 0b10101, 0b11001, 0b10001, 0b01110}},
    {'1', {0b00100, 0b01100, 0b00100, 0b00100, 0b00100, 0b00100, 0b01110}},
    {'2', {0b01110, 0b10001, 0b00001, 0b00010, 0b00100, 0b01000, 0b11111}},
    {'3', {0b11111, 0b00010, 0b00100, 0b00010, 0b00001, 0b10001, 0b01110}},
    {'4', {0b00010, 0b00110, 0b01010, 0b10010, 0b11111, 0b00010, 0b00010}},
    {'5', {0b11111, 0b10000, 0b11110, 0b00001, 0b00001, 0b10001, 0b01110}},
    {'6', {0b00110, 0b01000, 0b10000, 0b11110, 0b10001, 0b10001, 0b01110}},
    {'7', {0b11111, 0b00001, 0b00010, 0b00100, 0b01000, 0b01000, 0b01000}},
    {'8', {0b01110, 0b10001, 0b10001, 0b01110, 0b10001, 0b10001, 0b01110}},
    {'9', {0b01110, 0b10001, 0b10001, 0b01111, 0b00001, 0b00010, 0b01100}},
    {'.', {0b00000, 0b00000, 0b00000, 0b00000, 0b00000, 0b01100, 0b01100}},
    {':', {0b00000, 0b01100, 0b01100, 0b00000, 0b01100, 0b01100, 0b00000}},
    {'-', {0b00000, 0b00000, 0b00000, 0b11111, 0b00000, 0b00000, 0b00000}},
    {'k', {0b10000, 0b10000, 0b10010, 0b10100, 0b11000, 0b10100, 0b10010}},
    {'H', {0b10001, 0b10001, 0b10001, 0b11111, 0b10001, 0b10001, 0b10001}},
    {'z', {0b00000, 0b00000, 0b11111, 0b00010, 0b00100, 0b01000, 0b11111}},
    {'s', {0b00000, 0b00000, 0b01111, 0b10000, 0b01110, 0b00001, 0b11110}},
    {'d', {0b00001, 0b00001, 0b01101, 0b10011, 0b10001, 0b10001, 0b01111}},
    {'B', {0b11110, 0b10001, 0b10001, 0b11110, 0b10001, 0b10001, 0b11110}},
    {' ', {0, 0, 0, 0, 0, 0, 0}},
}};

constexpr int glyphWidth = 5;
constexpr int glyphHeight = 7;
constexpr int glyphAdvance = 6;

const Glyph* findGlyph (char c) noexcept
{
    for (const auto& glyph : font)
        if (glyph.character == c)
            return &glyph;
    return nullptr;
}

/** Width in pixels of `text` at `scale` (no trailing spacing). */
int textWidth (std::string_view text, int scale) noexcept
{
    if (text.empty())
        return 0;
    return (static_cast<int> (text.size()) * glyphAdvance - (glyphAdvance - glyphWidth)) * scale;
}

// ---------------------------------------------------------------------------------------------------------------
// Pixel canvas.
class Canvas
{
public:
    explicit Canvas (SpectrogramImage& image)
        : image_ (image)
    {
    }

    void fill (int x, int y, int w, int h, RgbColour colour) noexcept
    {
        const auto& layout = image_.layout;
        const auto left = std::max (x, 0);
        const auto right = std::min (x + w, layout.width);
        const auto top = std::max (y, 0);
        const auto bottom = std::min (y + h, layout.height);
        if (left >= right || top >= bottom)
            return;
        // Raw pointers: this runs for every pixel of the image, and checked vector access is slow in Debug builds.
        auto* const pixels = image_.rgb.data();
        for (int yy = top; yy < bottom; ++yy)
        {
            auto* p = pixels + (static_cast<std::size_t> (yy) * static_cast<std::size_t> (layout.width) +
                                static_cast<std::size_t> (left)) *
                                   3;
            for (int xx = left; xx < right; ++xx, p += 3)
            {
                p[0] = colour[0];
                p[1] = colour[1];
                p[2] = colour[2];
            }
        }
    }

    /** Start of the pixel (x, y), which must lie inside the image; pixels run left to right, 3 bytes each. */
    [[nodiscard]] std::uint8_t* pixelPointer (int x, int y) noexcept
    {
        return image_.rgb.data() + (static_cast<std::size_t> (y) * static_cast<std::size_t> (image_.layout.width) +
                                    static_cast<std::size_t> (x)) *
                                       3;
    }

    [[nodiscard]] std::size_t rowStride() const noexcept { return static_cast<std::size_t> (image_.layout.width) * 3; }

    /** Draws `text` with its top-left corner at (x, y); characters without a glyph are skipped as blanks. */
    void text (int x, int y, std::string_view text, int scale, RgbColour colour) noexcept
    {
        for (std::size_t i = 0; i < text.size(); ++i)
        {
            const auto* glyph = findGlyph (text[i]);
            if (glyph == nullptr)
                continue;
            const auto originX = x + static_cast<int> (i) * glyphAdvance * scale;
            for (int row = 0; row < glyphHeight; ++row)
                for (int col = 0; col < glyphWidth; ++col)
                    if ((glyph->rows[static_cast<std::size_t> (row)] >> (glyphWidth - 1 - col)) & 1)
                        fill (originX + col * scale, y + row * scale, scale, scale, colour);
        }
    }

private:
    SpectrogramImage& image_;
};

// ---------------------------------------------------------------------------------------------------------------
// Margins in font dots (multiplied by layout.scale).
constexpr int tickDots = 3;
constexpr int gapDots = 2;
// Unit labels "Hz" / "dB" sit above the plot, clear of the top tick label that is centred on the top edge.
constexpr int topDots = gapDots + glyphHeight + gapDots + (glyphHeight + 1) / 2;
constexpr int bottomDots = tickDots + gapDots + glyphHeight + gapDots;        // time labels
constexpr int leftDots = gapDots + 3 * glyphAdvance - 1 + gapDots + tickDots; // "20k"
constexpr int colourBarDots = 6;
constexpr int rightDots = 2 * gapDots + colourBarDots + tickDots + gapDots + 4 * glyphAdvance - 1 + gapDots; // "-100"

double logRange() noexcept
{
    return std::log (spectrogramMaxHz / spectrogramMinHz);
}

/** Frequency at log position u (0 = bottom edge = spectrogramMinHz, 1 = top edge). */
double frequencyAt (double u) noexcept
{
    return spectrogramMinHz * std::exp (u * logRange());
}

/** y pixel boundary of frequency `hz` on the plot (plotY = top edge). */
int frequencyY (const SpectrogramLayout& layout, double hz) noexcept
{
    const auto u = std::log (hz / spectrogramMinHz) / logRange();
    return layout.plotY + static_cast<int> (std::lround (static_cast<double> (layout.plotHeight) * (1.0 - u)));
}

/** Per plot row: the bins to take the maximum of and the interpolation point at the row's centre frequency. */
struct RowMapping
{
    bool hasData = false;
    std::size_t maxFirst = 0; ///< First bin whose centre lies in the row's band.
    std::size_t maxLast = 0;  ///< One past the last such bin (maxFirst == maxLast: none).
    std::size_t lower = 0;    ///< Interpolation: bins lower and lower + 1, weight `fraction` on the upper one.
    double fraction = 0.0;
};

std::vector<RowMapping> mapRows (const SpectrogramLayout& layout, double binWidthHz, std::size_t numBins)
{
    std::vector<RowMapping> rows (static_cast<std::size_t> (layout.plotHeight));
    const auto lastBin = static_cast<double> (numBins - 1);
    for (int row = 0; row < layout.plotHeight; ++row)
    {
        auto& mapping = rows[static_cast<std::size_t> (row)];
        const auto centre = spectrogramRowFrequency (layout, row) / binWidthHz;
        if (!(centre <= lastBin))
            continue; // above Nyquist
        mapping.hasData = true;
        const auto h = static_cast<double> (layout.plotHeight);
        const auto lowBin = frequencyAt (static_cast<double> (layout.plotHeight - 1 - row) / h) / binWidthHz;
        const auto highBin = frequencyAt (static_cast<double> (layout.plotHeight - row) / h) / binWidthHz;
        mapping.maxFirst = static_cast<std::size_t> (std::ceil (lowBin));
        mapping.maxLast = std::min (numBins, static_cast<std::size_t> (std::ceil (highBin)));
        mapping.maxLast = std::max (mapping.maxFirst, mapping.maxLast);
        const auto lower = std::min (std::floor (centre), lastBin - 1.0);
        mapping.lower = static_cast<std::size_t> (lower);
        mapping.fraction = centre - lower;
    }
    return rows;
}

std::uint8_t colourIndex (double power, double floorDb, double ceilingDb) noexcept
{
    if (!(power > 0.0) || !std::isfinite (power))
        return 0;
    const auto db = 10.0 * std::log10 (power);
    const auto position = (db - floorDb) / (ceilingDb - floorDb);
    return static_cast<std::uint8_t> (std::lround (std::clamp (position, 0.0, 1.0) * 255.0));
}

/** Analyses the plot columns and paints the plot area. */
void paintPlot (Canvas& canvas, const SpectrogramLayout& layout, std::span<const float* const> channels,
                std::int64_t numSamples, double sampleRate, double floorDb, double ceilingDb)
{
    const auto& colours = spectrogramColourMap();
    const auto fftSize = static_cast<std::int64_t> (spectrogramFftSize (sampleRate));
    const auto order = static_cast<int> (std::lround (std::log2 (static_cast<double> (fftSize))));
    const auto numBins = static_cast<std::size_t> (fftSize / 2 + 1);
    const auto rows = mapRows (layout, sampleRate / static_cast<double> (fftSize), numBins);

    // Hann window as measureSpectrum(); amplitude normalisation 2 / sum(w) makes a full-scale bin-centred sine 1.0,
    // so power = |2 X / sum(w)|^2 and a full-scale sine reads 0 dBFS.
    std::vector<float> window (static_cast<std::size_t> (fftSize));
    double windowSum = 0.0;
    for (std::int64_t n = 0; n < fftSize; ++n)
    {
        const auto s = std::sin (std::numbers::pi * (static_cast<double> (n) + 0.5) / static_cast<double> (fftSize));
        window[static_cast<std::size_t> (n)] = static_cast<float> (s * s);
        windowSum += s * s;
    }
    const auto scale = 4.0 / (windowSum * windowSum);

    const auto columnSamples = static_cast<double> (numSamples) / static_cast<double> (layout.plotWidth);
    const auto framesPerColumn = std::max<std::int64_t> (
        1, static_cast<std::int64_t> (std::ceil (columnSamples / static_cast<double> (fftSize / 2))));

    // The loops below run for every sample, bin and pixel, so they use raw pointers: checked std::vector access and
    // std::complex calls are not inlined in Debug builds (MSVC Debug was several times slower, T-109).
    SpectrogramFft fft (order);
    std::vector<float> work (static_cast<std::size_t> (2 * fftSize));
    std::vector<double> power (numBins);
    auto* const workData = work.data();
    auto* const powerData = power.data();
    const auto* const windowData = window.data();
    const auto* const rowData = rows.data();
    const auto* const colourData = colours.data();
    const auto hasAudio = !channels.empty() && numSamples > 0;
    const auto rowStride = canvas.rowStride();

    for (int column = 0; column < layout.plotWidth; ++column)
    {
        std::fill (power.begin(), power.end(), 0.0);
        if (hasAudio)
        {
            for (std::int64_t frame = 0; frame < framesPerColumn; ++frame)
            {
                const auto centre =
                    columnSamples * (static_cast<double> (column) +
                                     (static_cast<double> (frame) + 0.5) / static_cast<double> (framesPerColumn));
                const auto start = static_cast<std::int64_t> (std::llround (centre)) - fftSize / 2;
                for (const auto* channel : channels)
                {
                    if (channel == nullptr)
                        continue; // a silent channel still counts in the average
                    const auto first = std::clamp<std::int64_t> (-start, 0, fftSize);
                    const auto last = std::max (first, std::min<std::int64_t> (fftSize, numSamples - start));
                    std::fill (workData, workData + first, 0.0f);
                    for (auto n = first; n < last; ++n)
                    {
                        const auto sample = channel[start + n];
                        const auto value = std::isfinite (sample) ? static_cast<double> (sample) : 0.0;
                        workData[n] = static_cast<float> (value * static_cast<double> (windowData[n]));
                    }
                    std::fill (workData + last, workData + fftSize, 0.0f);
                    fft.performRealOnlyForwardTransform (workData);
                    for (std::size_t k = 0; k < numBins; ++k)
                    {
                        const auto re = static_cast<double> (workData[2 * k]);
                        const auto im = static_cast<double> (workData[2 * k + 1]);
                        powerData[k] += re * re + im * im;
                    }
                }
            }
            const auto average =
                scale / (static_cast<double> (framesPerColumn) * static_cast<double> (channels.size()));
            for (std::size_t k = 0; k < numBins; ++k)
                powerData[k] = std::isfinite (powerData[k]) ? powerData[k] * average : 0.0;
        }

        auto* pixel = canvas.pixelPointer (layout.plotX + column, layout.plotY);
        for (int row = 0; row < layout.plotHeight; ++row, pixel += rowStride)
        {
            const auto& mapping = rowData[row];
            auto colour = spectrogramNoDataColour;
            if (mapping.hasData)
            {
                auto value = powerData[mapping.lower] * (1.0 - mapping.fraction) +
                             powerData[mapping.lower + 1] * mapping.fraction;
                for (auto k = mapping.maxFirst; k < mapping.maxLast; ++k)
                    value = std::max (value, powerData[k]);
                colour = colourData[colourIndex (value, floorDb, ceilingDb)];
            }
            pixel[0] = colour[0];
            pixel[1] = colour[1];
            pixel[2] = colour[2];
        }
    }
}

std::string frequencyLabel (int hz)
{
    return hz >= 1000 ? std::to_string (hz / 1000) + "k" : std::to_string (hz);
}

void paintFrequencyAxis (Canvas& canvas, const SpectrogramLayout& layout)
{
    const auto s = layout.scale;
    constexpr std::array<int, 10> ticks{20, 50, 100, 200, 500, 1000, 2000, 5000, 10000, 20000};
    // Use every second tick when the labels would touch.
    const auto labelPitch = (glyphHeight + gapDots) * s;
    const auto spacing = frequencyY (layout, 50.0) - frequencyY (layout, 100.0);
    const std::size_t step = spacing >= labelPitch ? 1 : 2;
    for (std::size_t i = 0; i < ticks.size(); i += step)
    {
        const auto y = std::min (frequencyY (layout, ticks[i]), layout.plotY + layout.plotHeight - 1);
        canvas.fill (layout.plotX - tickDots * s, y, tickDots * s, std::max (1, s / 2), textColour);
        const auto label = frequencyLabel (ticks[i]);
        const auto textX = layout.plotX - (tickDots + gapDots) * s - textWidth (label, s);
        const auto textY = std::clamp (y - glyphHeight * s / 2, 0, layout.height - glyphHeight * s);
        canvas.text (textX, textY, label, s, textColour);
    }
    canvas.text (layout.plotX - (tickDots + gapDots) * s - textWidth ("Hz", s), gapDots * s, "Hz", s, textColour);
}

std::string timeLabel (double seconds, double step, bool minutes)
{
    char buffer[32];
    if (minutes)
    {
        // Clamped so that the conversion is always defined (the caller bounds the axis far below this).
        const auto total = static_cast<long long> (std::llround (std::clamp (seconds, 0.0, 1e15)));
        std::snprintf (buffer, sizeof (buffer), "%lld:%02lld", total / 60, total % 60);
        return buffer;
    }
    const auto decimals = step < 0.1 - 1e-9 ? 2 : (step < 1.0 - 1e-9 ? (std::abs (step - 0.25) < 1e-9 ? 2 : 1) : 0);
    std::snprintf (buffer, sizeof (buffer), "%.*fs", decimals, seconds);
    return buffer;
}

/** Upper bound on the ticks of one axis, so that the label loops end even for an absurd time axis (e.g. a tiny
    sample rate gives a huge duration). The options are clamped, so normal images stay far below it. */
constexpr int maxAxisTicks = 1000;

void paintTimeAxis (Canvas& canvas, const SpectrogramLayout& layout, double startSeconds, double duration)
{
    const auto s = layout.scale;
    const auto tickY = layout.plotY + layout.plotHeight;
    const auto textY = tickY + (tickDots + gapDots) * s;
    const auto endSeconds = startSeconds + duration;
    const auto minutes = endSeconds >= 60.0;
    if (!(duration > 0.0))
    {
        canvas.fill (layout.plotX, tickY, std::max (1, s / 2), tickDots * s, textColour);
        canvas.text (layout.plotX, textY, timeLabel (startSeconds, 1.0, minutes), s, textColour);
        return;
    }

    constexpr std::array<double, 20> steps{0.01, 0.02, 0.05, 0.1, 0.2, 0.25, 0.5, 1,   2,    5,
                                           10,   15,   30,   60,  120, 300,  600, 900, 1800, 3600};
    const auto pixelsPerSecond = static_cast<double> (layout.plotWidth) / duration;
    auto step = steps.back();
    for (const auto candidate : steps)
    {
        const auto widest = std::max (textWidth (timeLabel (endSeconds, candidate, minutes && candidate >= 1.0), s),
                                      textWidth (timeLabel (startSeconds, candidate, minutes && candidate >= 1.0), s));
        if (candidate * pixelsPerSecond >= static_cast<double> (widest + 4 * glyphAdvance * s))
        {
            step = candidate;
            break;
        }
    }
    const auto useMinutes = minutes && step >= 1.0;

    int lastTextEnd = -1;
    auto index = static_cast<long long> (std::ceil (startSeconds / step - 1e-9));
    for (int tick = 0; tick < maxAxisTicks; ++tick, ++index)
    {
        const auto t = static_cast<double> (index) * step;
        if (t > endSeconds + 1e-9)
            break;
        const auto offset =
            std::clamp ((t - startSeconds) * pixelsPerSecond, 0.0, static_cast<double> (layout.plotWidth - 1));
        const auto x = layout.plotX + static_cast<int> (std::lround (offset));
        canvas.fill (x, tickY, std::max (1, s / 2), tickDots * s, textColour);
        const auto label = timeLabel (t, step, useMinutes);
        const auto width = textWidth (label, s);
        const auto textX = std::clamp (x - width / 2, 0, layout.width - width);
        if (textX > lastTextEnd)
        {
            canvas.text (textX, textY, label, s, textColour);
            lastTextEnd = textX + width + glyphAdvance * s;
        }
    }
}

void paintColourBar (Canvas& canvas, const SpectrogramLayout& layout, double floorDb, double ceilingDb)
{
    const auto s = layout.scale;
    const auto& colours = spectrogramColourMap();
    for (int row = 0; row < layout.plotHeight; ++row)
    {
        const auto position = 1.0 - (static_cast<double> (row) + 0.5) / static_cast<double> (layout.plotHeight);
        const auto index = static_cast<std::size_t> (std::lround (position * 255.0));
        canvas.fill (layout.colourBarX, layout.plotY + row, layout.colourBarWidth, 1, colours[index]);
    }

    // Labels every `step` dB, chosen so that they do not touch.
    const auto range = ceilingDb - floorDb;
    const auto pixelsPerDb = static_cast<double> (layout.plotHeight) / range;
    constexpr std::array<double, 9> steps{1, 2, 5, 10, 20, 25, 50, 100, 200};
    auto step = steps.back();
    for (const auto candidate : steps)
        if (candidate * pixelsPerDb >= static_cast<double> (3 * glyphHeight * s))
        {
            step = candidate;
            break;
        }
    const auto tickX = layout.colourBarX + layout.colourBarWidth;
    auto index = static_cast<long long> (std::ceil (floorDb / step - 1e-9));
    for (int tick = 0; tick < maxAxisTicks; ++tick, ++index)
    {
        const auto db = static_cast<double> (index) * step;
        if (db > ceilingDb + 1e-9)
            break;
        const auto y = std::min (layout.plotY + static_cast<int> (std::lround ((ceilingDb - db) * pixelsPerDb)),
                                 layout.plotY + layout.plotHeight - 1);
        canvas.fill (tickX, y, tickDots * s, std::max (1, s / 2), textColour);
        const auto label = std::to_string (static_cast<long long> (std::llround (db)));
        const auto textY = std::clamp (y - glyphHeight * s / 2, 0, layout.height - glyphHeight * s);
        canvas.text (tickX + (tickDots + gapDots) * s, textY, label, s, textColour);
    }
    canvas.text (layout.colourBarX, gapDots * s, "dB", s, textColour);
}
} // namespace

RgbColour SpectrogramImage::pixel (int x, int y) const noexcept
{
    if (x < 0 || y < 0 || x >= layout.width || y >= layout.height)
        return {0, 0, 0};
    const auto offset =
        (static_cast<std::size_t> (y) * static_cast<std::size_t> (layout.width) + static_cast<std::size_t> (x)) * 3;
    return {rgb[offset], rgb[offset + 1], rgb[offset + 2]};
}

int spectrogramFftSize (double sampleRate) noexcept
{
    if (sampleRate > 96000.0)
        return 16384;
    if (sampleRate > 48000.0)
        return 8192;
    return 4096;
}

SpectrogramLayout spectrogramLayout (int width, int height) noexcept
{
    SpectrogramLayout layout;
    layout.width = std::clamp (width, spectrogramMinWidth, spectrogramMaxSize);
    layout.height = std::clamp (height, spectrogramMinHeight, spectrogramMaxSize);
    layout.scale = std::clamp (std::min (layout.width, layout.height) / 256, 1, 4);
    const auto s = layout.scale;
    layout.plotX = leftDots * s;
    layout.plotY = topDots * s;
    layout.plotWidth = layout.width - (leftDots + rightDots) * s;
    layout.plotHeight = layout.height - (topDots + bottomDots) * s;
    layout.colourBarX = layout.plotX + layout.plotWidth + 2 * gapDots * s;
    layout.colourBarWidth = colourBarDots * s;
    return layout;
}

double spectrogramRowFrequency (const SpectrogramLayout& layout, int row) noexcept
{
    const auto h = static_cast<double> (layout.plotHeight);
    return frequencyAt ((h - 1.0 - static_cast<double> (row) + 0.5) / h);
}

SpectrogramScale sanitiseSpectrogramOptions (const SpectrogramOptions& options) noexcept
{
    const SpectrogramOptions defaults;
    SpectrogramScale scale{defaults.floorDb, defaults.ceilingDb, 0.0};
    if (std::isfinite (options.floorDb) && std::isfinite (options.ceilingDb))
    {
        const auto ceilingDb = std::clamp (options.ceilingDb, spectrogramMinDb, spectrogramMaxDb);
        const auto floorDb = std::clamp (options.floorDb, spectrogramMinDb, spectrogramMaxDb);
        if (ceilingDb - floorDb >= spectrogramMinDbRange)
        {
            scale.ceilingDb = ceilingDb;
            scale.floorDb = std::max (floorDb, ceilingDb - spectrogramMaxDbRange);
        }
    }
    if (std::isfinite (options.startSeconds))
        scale.startSeconds = std::clamp (options.startSeconds, 0.0, spectrogramMaxStartSeconds);
    return scale;
}

SpectrogramImage renderSpectrogram (std::span<const float* const> channels, std::int64_t numSamples, double sampleRate,
                                    const SpectrogramOptions& options)
{
    SpectrogramImage image;
    image.layout = spectrogramLayout (options.width, options.height);
    const auto& layout = image.layout;
    image.rgb.resize (static_cast<std::size_t> (layout.width) * static_cast<std::size_t> (layout.height) * 3);
    Canvas canvas (image);
    canvas.fill (0, 0, layout.width, layout.height, backgroundColour);

    const auto [floorDb, ceilingDb, startSeconds] = sanitiseSpectrogramOptions (options);

    const auto validRate = sampleRate > 0.0 && std::isfinite (sampleRate);
    numSamples = std::max<std::int64_t> (0, numSamples);
    if (validRate)
    {
        image.fftSize = spectrogramFftSize (sampleRate);
        image.durationSeconds = static_cast<double> (numSamples) / sampleRate;
        paintPlot (canvas, layout, channels, numSamples, sampleRate, floorDb, ceilingDb);
    }
    else
    {
        canvas.fill (layout.plotX, layout.plotY, layout.plotWidth, layout.plotHeight, spectrogramNoDataColour);
    }

    paintFrequencyAxis (canvas, layout);
    paintTimeAxis (canvas, layout, startSeconds, image.durationSeconds);
    paintColourBar (canvas, layout, floorDb, ceilingDb);
    return image;
}

SpectrogramImage renderSpectrogram (const juce::AudioBuffer<float>& buffer, double sampleRate,
                                    const SpectrogramOptions& options)
{
    std::vector<const float*> channels;
    for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
        channels.push_back (buffer.getReadPointer (ch));
    return renderSpectrogram (channels, buffer.getNumSamples(), sampleRate, options);
}

juce::MemoryBlock encodeSpectrogramPng (const SpectrogramImage& image)
{
    const auto& layout = image.layout;
    juce::MemoryBlock png;
    if (layout.width <= 0 || layout.height <= 0 ||
        image.rgb.size() < static_cast<std::size_t> (layout.width) * static_cast<std::size_t> (layout.height) * 3)
        return png;

    // A software image: no display or graphics context is involved.
    juce::Image pixels (juce::Image::RGB, layout.width, layout.height, false, juce::SoftwareImageType());
    {
        // Row by row through raw pointers: per-pixel BitmapData::setPixelColour() is slow in Debug builds (T-109).
        const juce::Image::BitmapData data (pixels, juce::Image::BitmapData::writeOnly);
        const auto* source = image.rgb.data();
        for (int y = 0; y < layout.height; ++y)
        {
            auto* target = data.getLinePointer (y);
            for (int x = 0; x < layout.width; ++x, source += 3, target += data.pixelStride)
                reinterpret_cast<juce::PixelRGB*> (target)->setARGB (255, source[0], source[1], source[2]);
        }
    }
    juce::MemoryOutputStream stream;
    juce::PNGImageFormat format;
    if (format.writeImageToStream (pixels, stream))
        png = stream.getMemoryBlock();
    return png;
}

juce::MemoryBlock renderSpectrogramPng (const juce::AudioBuffer<float>& buffer, double sampleRate,
                                        const SpectrogramOptions& options)
{
    return encodeSpectrogramPng (renderSpectrogram (buffer, sampleRate, options));
}
} // namespace vibe::analysis
