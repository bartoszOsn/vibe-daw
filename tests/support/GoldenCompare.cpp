#include "support/GoldenCompare.h"

#include <cmath>
#include <cstdlib>
#include <memory>
#include <sstream>

#ifndef VIBE_GOLDENS_DIR
#error "VIBE_GOLDENS_DIR must be defined (absolute path of tests/goldens)"
#endif

namespace vibe::test
{
namespace
{
std::unique_ptr<juce::AudioFormatReader> openReader (juce::AudioFormatManager& formats, const juce::File& file)
{
    if (!file.existsAsFile())
        return nullptr;
    return std::unique_ptr<juce::AudioFormatReader> (formats.createReaderFor (file));
}

std::string describeFormat (const juce::AudioFormatReader& reader)
{
    std::ostringstream out;
    out << reader.sampleRate << " Hz, " << reader.numChannels << " ch, " << reader.lengthInSamples << " samples, "
        << reader.bitsPerSample << (reader.usesFloatingPointData ? "-bit float" : "-bit int");
    return out.str();
}

bool isPlainFileName (const juce::String& name)
{
    // No separators, no drive prefix ("C:x" on Windows), no "..", not ".".
    return name.isNotEmpty() && !name.containsAnyOf ("/\\:") && !name.contains ("..") && name != ".";
}

double toDb (double linear)
{
    return linear > 0.0 ? 20.0 * std::log10 (linear) : -std::numeric_limits<double>::infinity();
}
} // namespace

AudioCompareResult compareAudioFiles (const juce::File& rendered, const juce::File& golden,
                                      const GoldenTolerance& tolerance)
{
    AudioCompareResult result;

    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    const auto renderedReader = openReader (formats, rendered);
    const auto goldenReader = openReader (formats, golden);

    if (renderedReader == nullptr || goldenReader == nullptr)
    {
        result.formatMismatch = true;
        result.summary =
            "cannot read " +
            (renderedReader == nullptr ? rendered.getFullPathName() : golden.getFullPathName()).toStdString();
        return result;
    }

    std::ostringstream summary;
    summary << "rendered: " << describeFormat (*renderedReader) << "; golden: " << describeFormat (*goldenReader);

    std::ostringstream mismatches;
    if (!juce::exactlyEqual (renderedReader->sampleRate, goldenReader->sampleRate))
        mismatches << " sample rate differs;";
    if (renderedReader->numChannels != goldenReader->numChannels)
        mismatches << " channel count differs;";
    if (renderedReader->lengthInSamples != goldenReader->lengthInSamples)
        mismatches << " length differs;";

    if (!mismatches.str().empty())
    {
        result.formatMismatch = true;
        result.summary = "format mismatch:" + mismatches.str() + " " + summary.str();
        return result;
    }

    const auto numChannels = static_cast<int> (renderedReader->numChannels);
    const auto length = renderedReader->lengthInSamples;
    constexpr int chunk = 1 << 15;

    juce::AudioBuffer<float> a (numChannels, chunk);
    juce::AudioBuffer<float> b (numChannels, chunk);
    double sumSquares = 0.0;

    for (juce::int64 start = 0; start < length; start += chunk)
    {
        const auto n = static_cast<int> (std::min<juce::int64> (chunk, length - start));
        if (!renderedReader->read (&a, 0, n, start, true, true) || !goldenReader->read (&b, 0, n, start, true, true))
        {
            result.formatMismatch = true;
            result.summary = "read error at sample " + std::to_string (start) + "; " + summary.str();
            return result;
        }

        for (int ch = 0; ch < numChannels; ++ch)
        {
            const auto* x = a.getReadPointer (ch);
            const auto* y = b.getReadPointer (ch);
            for (int i = 0; i < n; ++i)
            {
                if (!result.nonFinite && (!std::isfinite (x[i]) || !std::isfinite (y[i])))
                {
                    result.nonFinite = true;
                    result.nonFiniteInRendered = !std::isfinite (x[i]);
                    result.nonFiniteChannel = ch;
                    result.nonFiniteSample = start + i;
                }
                if (result.nonFinite)
                    continue; // keep scanning cheaply; the numeric stats are meaningless now

                const auto d = static_cast<double> (x[i]) - static_cast<double> (y[i]);
                sumSquares += d * d;
                const auto absDiff = static_cast<float> (std::abs (d));
                if (absDiff > result.maxAbsDiff)
                {
                    result.maxAbsDiff = absDiff;
                    result.maxAbsDiffChannel = ch;
                    result.maxAbsDiffSample = start + i;
                }
            }
        }
    }

    if (result.nonFinite)
    {
        std::ostringstream out;
        out << "MISMATCH: non-finite sample (NaN or Inf) in " << (result.nonFiniteInRendered ? "rendered" : "golden")
            << " file at channel " << result.nonFiniteChannel << ", sample " << result.nonFiniteSample << "; "
            << summary.str();
        result.summary = out.str();
        return result;
    }

    const auto totalSamples = static_cast<double> (length) * numChannels;
    result.rmsDiffDb =
        totalSamples > 0.0 ? toDb (std::sqrt (sumSquares / totalSamples)) : -std::numeric_limits<double>::infinity();

    const bool sampleOk = result.maxAbsDiff <= tolerance.maxAbsSampleDiff;
    const bool rmsOk = result.rmsDiffDb <= tolerance.maxRmsDiffDb;
    result.equal = sampleOk && rmsOk;

    std::ostringstream out;
    out << (result.equal ? "match" : "MISMATCH") << ": max abs diff " << result.maxAbsDiff << " ("
        << toDb (result.maxAbsDiff) << " dBFS) at channel " << result.maxAbsDiffChannel << ", sample "
        << result.maxAbsDiffSample << " (limit " << tolerance.maxAbsSampleDiff << (sampleOk ? ", ok" : ", EXCEEDED")
        << "); RMS diff " << result.rmsDiffDb << " dBFS (limit " << tolerance.maxRmsDiffDb
        << (rmsOk ? " dBFS, ok" : " dBFS, EXCEEDED") << "); " << summary.str();
    result.summary = out.str();
    return result;
}

juce::File defaultGoldenDirectory()
{
    return juce::File (VIBE_GOLDENS_DIR);
}

bool updateGoldensRequested()
{
    const char* value = std::getenv ("VIBE_UPDATE_GOLDENS"); // NOLINT(concurrency-mt-unsafe): test-only read
    return value != nullptr && std::string (value) == "1";
}

GoldenResult compareWithGolden (const juce::File& rendered, const juce::String& goldenName,
                                const GoldenTolerance& tolerance, const juce::File& goldenDirectory)
{
    GoldenResult result;

    if (!isPlainFileName (goldenName))
    {
        result.message = "invalid golden name \"" + goldenName.toStdString() +
                         "\": must be a plain file name inside the goldens folder (no '/', '\\', ':' or '..')";
        return result;
    }

    result.goldenFile = goldenDirectory.getChildFile (goldenName);
    const auto goldenPath = result.goldenFile.getFullPathName().toStdString();
    const bool update = updateGoldensRequested();

    if (!rendered.existsAsFile())
    {
        result.message = "rendered file does not exist: " + rendered.getFullPathName().toStdString();
        return result;
    }

    if (result.goldenFile.existsAsFile())
    {
        result.comparison = compareAudioFiles (rendered, result.goldenFile, tolerance);
        if (result.comparison->equal)
        {
            result.passed = true;
            result.message = "golden " + goldenPath + ": " + result.comparison->summary;
            return result;
        }
        if (!update)
        {
            result.message = "golden " + goldenPath + " differs: " + result.comparison->summary +
                             ". If the change is intended, re-record with VIBE_UPDATE_GOLDENS=1 and explain why.";
            return result;
        }
    }
    else if (!update)
    {
        result.message = "golden " + goldenPath +
                         " does not exist. Record it by running the test with VIBE_UPDATE_GOLDENS=1, "
                         "then review and commit the new file.";
        return result;
    }

    // VIBE_UPDATE_GOLDENS=1 and the golden is missing or differs: (re)record it, but never a broken render.
    if (const auto self = compareAudioFiles (rendered, rendered, tolerance); self.nonFinite || self.formatMismatch)
    {
        result.message =
            "VIBE_UPDATE_GOLDENS=1 but the render cannot be recorded as golden " + goldenPath + ": " + self.summary;
        return result;
    }

    const bool existed = result.goldenFile.existsAsFile();
    if (!goldenDirectory.createDirectory() || !rendered.copyFileTo (result.goldenFile))
    {
        result.message = "VIBE_UPDATE_GOLDENS=1 but writing golden " + goldenPath + " failed";
        return result;
    }

    result.passed = true;
    result.updated = true;
    result.message = std::string ("VIBE_UPDATE_GOLDENS=1: ") + (existed ? "overwrote" : "created") + " golden " +
                     goldenPath + (existed ? " (was: " + result.comparison->summary + ")" : std::string()) +
                     ". Review and commit it.";
    return result;
}

bool writeWav (const juce::File& file, const juce::AudioBuffer<float>& buffer, double sampleRate, int bitDepth)
{
    if (bitDepth != 16 && bitDepth != 24 && bitDepth != 32)
        return false;

    file.deleteFile();
    std::unique_ptr<juce::OutputStream> stream = file.createOutputStream();
    if (stream == nullptr)
        return false;

    // WAV writes 32-bit as IEEE float. On success the writer takes ownership of the stream.
    juce::WavAudioFormat wav;
    const std::unique_ptr<juce::AudioFormatWriter> writer (wav.createWriterFor (
        stream.get(), sampleRate, static_cast<unsigned int> (buffer.getNumChannels()), bitDepth, {}, 0));
    if (writer == nullptr)
        return false;
    juce::ignoreUnused (stream.release()); // owned by the writer now

    return writer->writeFromAudioSampleBuffer (buffer, 0, buffer.getNumSamples());
}
} // namespace vibe::test
