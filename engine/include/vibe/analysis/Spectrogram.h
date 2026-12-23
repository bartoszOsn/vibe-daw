#pragma once

#include <juce_audio_basics/juce_audio_basics.h>

#include <array>
#include <cstdint>
#include <span>
#include <vector>

namespace vibe::analysis
{
/**
    STFT spectrogram rendered to an RGB image / PNG (T-062, part of the analysis "ears").

    A pure, offline function like measureLevels() and measureSpectrum(): it reads the samples, allocates its own
    scratch memory and keeps no state, so it may run on any thread except the audio thread. It needs no display,
    no message loop and no system font: pixels are computed in memory, labels are drawn with a built-in 5x7 bitmap
    font, and JUCE only encodes the finished pixels as PNG. The output is therefore byte-identical for the same input
    on the same platform (the FFT is SpectrogramFft, the same arithmetic everywhere; maths library functions such as
    std::log10 may still differ in the last bit between platforms).

    Image layout (all sizes scale with layout.scale = clamp(min(width, height) / 256, 1, 4)):
    - a plot area of plotWidth x plotHeight pixels; the frequency labels (20 ... 20k, unit "Hz" above) on the left,
      the time labels (seconds "1.5s", or "m:ss" from one minute on) below, and a dB colour bar with its labels
      (unit "dB" above) on the right. Ticks are drawn outside the plot so no data pixel is covered.

    Analysis:
    - FFT size spectrogramFftSize(sampleRate): 4096 up to 48 kHz, 8192 up to 96 kHz, 16384 above (about 85 ms at
      any rate). Hann window w[n] = sin^2(pi (n + 0.5) / N) as in measureSpectrum().
    - Time: plot column c covers the time [c, c + 1) * duration / plotWidth. The column's power is the mean power of
      k = max(1, ceil(columnSamples / (N / 2))) frames whose centres are spread evenly across the column, so frames
      overlap by at least 50 % and no material between columns is skipped however long the input is. The signal is
      assumed silent outside the buffer (frames at the edges are zero-padded, as in ADR-061).
    - Level: amplitude spectrum in dBFS, 20 log10(2 |X[k]| / sum(w)), so a full-scale sine centred on a bin reads
      0 dBFS. Power is averaged over the column's frames and over channels (average channel power, as
      measureSpectrum(): out-of-phase channels do not cancel; a null channel counts as silent). Non-finite samples
      are treated as 0.
    - Frequency: a logarithmic axis from spectrogramMinHz (bottom edge) to spectrogramMaxHz (top edge). Plot row r
      (0 = top) covers one plotHeight-th of that log range. Its value is the maximum of (a) the power interpolated
      linearly between the two bins around the row's centre frequency and (b) the largest bin whose centre lies
      inside the row's band, so narrow peaks are never lost in wide high-frequency rows and low rows still change
      smoothly.
    - Colour: dB mapped linearly from floorDb (colour 0) to ceilingDb (colour 255) of the magma colour map
      (spectrogramColourMap()); values outside are clamped. Silence is colour 0.
    - Rows whose centre frequency lies above Nyquist (sample rates below 40 kHz) are painted spectrogramNoDataColour,
      a neutral grey that is not part of the colour map. An invalid sample rate paints the whole plot that way.
    - Empty input (no channels or no samples) gives a silent plot with a time axis of length 0.

    Limits for callers (T-066 exposes this to agents):
    - Options are sanitised by sanitiseSpectrogramOptions() (see there), so any value, including NaN, infinities
      and huge numbers, gives a valid image quickly. Each axis draws at most a bounded number of ticks.
    - Cost: rendering is O(duration) FFTs (about plotWidth * frames per column * channels). A short input takes
      about 1 s in a Debug build, 60 s of stereo 48 kHz about 4 s and 10 minutes about 30 s (Release is faster).
      Callers must run it off the message thread and off the RPC thread (e.g. on a worker thread).
    - Size: the image is width * height * 3 bytes in memory and the PNG grows with the pixel count and the
      signal's detail: about 0.5 MB worst case at the default 1024x512, but up to about 14 MB at the maximum
      4096x4096 (white noise). Callers that pass an agent-requested size (T-066) must cap the size themselves
      (e.g. to spectrogramDefaultMaxAgentSize per side) and/or check the encoded size against their limit.
*/

/** Bottom and top edge of the logarithmic frequency axis, Hz. */
inline constexpr double spectrogramMinHz = 20.0;
inline constexpr double spectrogramMaxHz = 20000.0;

/** Image size limits; requested sizes are clamped into them. */
inline constexpr int spectrogramMinWidth = 128;
inline constexpr int spectrogramMinHeight = 96;
inline constexpr int spectrogramMaxSize = 4096;

/** Suggested per-side size cap for callers that take the size from an agent (keeps the PNG well under 1 MB). Not
    enforced here: renderSpectrogram() itself accepts up to spectrogramMaxSize. */
inline constexpr int spectrogramDefaultMaxAgentSize = 1024;

/** Limits applied to SpectrogramOptions by sanitiseSpectrogramOptions(). */
inline constexpr double spectrogramMinDb = -300.0;        ///< Lowest accepted floorDb / ceilingDb, dBFS.
inline constexpr double spectrogramMaxDb = 60.0;          ///< Highest accepted floorDb / ceilingDb, dBFS.
inline constexpr double spectrogramMinDbRange = 1.0;      ///< Smallest ceilingDb - floorDb, dB.
inline constexpr double spectrogramMaxDbRange = 300.0;    ///< Largest ceilingDb - floorDb, dB.
inline constexpr double spectrogramMaxStartSeconds = 1e7; ///< Largest startSeconds (about 115 days).

using RgbColour = std::array<std::uint8_t, 3>;

/** Colour of plot rows above Nyquist (or of the whole plot for an invalid sample rate). */
inline constexpr RgbColour spectrogramNoDataColour{64, 64, 64};

struct SpectrogramOptions
{
    int width = 1024;          ///< Image width in pixels (clamped to spectrogramMinWidth..spectrogramMaxSize).
    int height = 512;          ///< Image height in pixels (clamped to spectrogramMinHeight..spectrogramMaxSize).
    double floorDb = -100.0;   ///< dBFS shown as the darkest colour (see sanitiseSpectrogramOptions()).
    double ceilingDb = 0.0;    ///< dBFS shown as the brightest colour (see sanitiseSpectrogramOptions()).
    double startSeconds = 0.0; ///< Time of the first sample on the time axis labels (e.g. the start of a range).
};

/** The dB scale and time offset that renderSpectrogram() actually uses. */
struct SpectrogramScale
{
    double floorDb = -100.0;
    double ceilingDb = 0.0;
    double startSeconds = 0.0;
};

/** Validates the options as renderSpectrogram() does:
    - floorDb and ceilingDb: if either is not finite, both take the defaults (-100, 0). Otherwise both are clamped
      into [spectrogramMinDb, spectrogramMaxDb]; if then ceilingDb - floorDb < spectrogramMinDbRange (including a
      ceiling at or below the floor) both take the defaults; if the range exceeds spectrogramMaxDbRange the floor is
      raised to ceilingDb - spectrogramMaxDbRange.
    - startSeconds: not finite gives 0; otherwise clamped into [0, spectrogramMaxStartSeconds].
    Width and height are clamped by spectrogramLayout(). */
[[nodiscard]] SpectrogramScale sanitiseSpectrogramOptions (const SpectrogramOptions& options) noexcept;

/** Pixel geometry of a spectrogram image; the plot rectangle is [plotX, plotX + plotWidth) x [plotY, plotY +
    plotHeight). */
struct SpectrogramLayout
{
    int width = 0;
    int height = 0;
    int scale = 1; ///< Pixel size of one font dot; margins scale with it.
    int plotX = 0;
    int plotY = 0;
    int plotWidth = 0;
    int plotHeight = 0;
    int colourBarX = 0;
    int colourBarWidth = 0;
};

/** A rendered spectrogram: tightly packed 8-bit RGB pixels, row by row from the top. */
struct SpectrogramImage
{
    SpectrogramLayout layout;
    std::vector<std::uint8_t> rgb; ///< layout.width * layout.height * 3 bytes.
    int fftSize = 0;               ///< 0 when the sample rate is invalid.
    double durationSeconds = 0.0;  ///< Length of the analysed audio (the time axis).

    [[nodiscard]] RgbColour pixel (int x, int y) const noexcept;
};

/** FFT size used at `sampleRate`: 4096 up to 48 kHz, 8192 up to 96 kHz, 16384 above. */
[[nodiscard]] int spectrogramFftSize (double sampleRate) noexcept;

/** Layout of an image of the requested size (after clamping it into the size limits). */
[[nodiscard]] SpectrogramLayout spectrogramLayout (int width, int height) noexcept;

/** Centre frequency in Hz of plot row `row` (0 = top row) of `layout`. */
[[nodiscard]] double spectrogramRowFrequency (const SpectrogramLayout& layout, int row) noexcept;

/** The 256-entry magma colour map (dark to bright) used for the dB scale. */
[[nodiscard]] const std::array<RgbColour, 256>& spectrogramColourMap() noexcept;

/** Renders `numSamples` samples of each channel (each pointer must have numSamples samples, or be null = silent). */
[[nodiscard]] SpectrogramImage renderSpectrogram (std::span<const float* const> channels, std::int64_t numSamples,
                                                  double sampleRate, const SpectrogramOptions& options = {});

/** renderSpectrogram() over every channel of `buffer`. */
[[nodiscard]] SpectrogramImage renderSpectrogram (const juce::AudioBuffer<float>& buffer, double sampleRate,
                                                  const SpectrogramOptions& options = {});

/** Encodes an image as PNG (8-bit RGB, no metadata, deterministic). */
[[nodiscard]] juce::MemoryBlock encodeSpectrogramPng (const SpectrogramImage& image);

/** renderSpectrogram() + encodeSpectrogramPng(). */
[[nodiscard]] juce::MemoryBlock renderSpectrogramPng (const juce::AudioBuffer<float>& buffer, double sampleRate,
                                                      const SpectrogramOptions& options = {});
} // namespace vibe::analysis
