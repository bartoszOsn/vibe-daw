#include "vibe/audio/TimeStretch.h"

#include "vibe/audio/PhaseJoin.h"

#include <juce_audio_formats/juce_audio_formats.h>
#include <rubberband/RubberBandStretcher.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <memory>
#include <utility>
#include <vector>

namespace vibe::audio
{
namespace
{
/** Samples given to the stretcher at once (also the granularity of cancelling). */
constexpr int blockSize = 4096;

/** Sends Rubber Band's messages (it prints warnings to stderr by default) nowhere. */
struct SilentLogger final : RubberBand::RubberBandStretcher::Logger
{
    void log (const char*) override {}
    void log (const char*, double) override {}
    void log (const char*, double, double) override {}
};

StretchResult failure (std::string message)
{
    StretchResult result;
    result.error = std::move (message);
    return result;
}

StretchResult cancelledResult()
{
    StretchResult result;
    result.cancelled = true;
    return result;
}

std::unique_ptr<juce::AudioFormatWriter> makeWriter (const juce::File& file, double sampleRate, unsigned int channels)
{
    std::unique_ptr<juce::OutputStream> stream = file.createOutputStream();
    if (stream == nullptr)
        return nullptr;
    juce::WavAudioFormat format;
    std::unique_ptr<juce::AudioFormatWriter> writer (
        format.createWriterFor (stream.get(), sampleRate, channels, 32, {}, 0)); // 32-bit WAV = float
    if (writer != nullptr)
        juce::ignoreUnused (stream.release()); // owned by the writer now
    return writer;
}

/** A piece of the source with one ratio, in samples. */
struct Part
{
    std::int64_t from = 0, to = 0;             ///< source
    std::int64_t targetFrom = 0, targetTo = 0; ///< copy
    double ratio = 1.0;
};

/** Neighbouring parts that are made in one go. */
struct Section
{
    std::vector<Part> parts;
    bool plainCopy = false; ///< neither stretched nor pitched: one part, as in the file
};

/** How a stretched section is joined to the file's own samples, in samples (ADR T-134-3). */
struct JoinLengths
{
    explicit JoinLengths (double sampleRate)
        : intoStretch (toSamples (0.005, sampleRate))
        , fade (toSamples (0.01, sampleRate))
        , turn (toSamples (0.15, sampleRate))
        , window (juce::nextPowerOfTwo (toSamples (0.05, sampleRate)))
        , margin (toSamples (0.002, sampleRate))
        , closest (fade / 2 + margin)
        , farthest (window / 2 + closest)
        , total (window + turn + farthest)
    {
    }

    /** How long before the end of a part with this ratio the middle of the fade back to the file lies. */
    [[nodiscard]] std::int64_t beforeMarker (double ratio) const
    {
        // The sound there is moved by distance * |ratio - 1|: closer to the marker if that would be over 10 ms
        // (at the smallest distance it is more again, from 2.4 times as long on).
        const auto strength = std::max (1.0, std::abs (ratio - 1.0) / 0.2);
        return std::max<std::int64_t> (closest, std::llround (farthest / (strength * strength)));
    }

    const int intoStretch; ///< crossfade before the first marker; the stretcher starts in phase
    const int fade;        ///< crossfade back to the file
    const int turn;        ///< the phases are turned before it for this long
    const int window;      ///< 85 ms at 48 kHz
    const int margin;      ///< from the end of the fade to the marker: the hit there is not touched
    const int closest;     ///< the least and
    const int farthest;    ///< the most that the middle of the fade lies before the marker
    const int total;       ///< all that the join looks at

private:
    static int toSamples (double seconds, double sampleRate) { return juce::roundToInt (seconds * sampleRate); }
};

/** Lets the stretcher arrive where the file goes on: at the join, and not only at the marker, both are at the same
    place of the file, so nothing between is lost or heard twice. The last of the parts becomes up to three: as it was,
    a little faster or slower for a short time, and from the join to the marker as long as in the file. */
void arriveAtJoin (std::vector<Part>& parts, const JoinLengths& lengths)
{
    const auto shorter = [] (const Part& part)
    { return std::min (part.to - part.from, part.targetTo - part.targetFrom); };
    // A marker very close to the last one gives way to the join.
    while (parts.size() > 1 && shorter (parts.back()) < 2 * lengths.closest)
    {
        const auto end = parts.back();
        parts.pop_back();
        auto& part = parts.back();
        part.to = end.to;
        part.targetTo = end.targetTo;
        part.ratio = static_cast<double> (part.targetTo - part.targetFrom) / static_cast<double> (part.to - part.from);
    }
    const auto last = parts.back();
    // Other markers stay where they are.
    const auto distance = std::min (lengths.beforeMarker (last.ratio), shorter (last) / 2);
    if (distance <= 0)
        return;
    parts.pop_back();
    auto from = last.from, targetFrom = last.targetFrom;
    const auto add = [&] (std::int64_t to, std::int64_t targetTo)
    {
        parts.push_back ({from, to, targetFrom, targetTo,
                          static_cast<double> (targetTo - targetFrom) / static_cast<double> (to - from)});
        from = to;
        targetFrom = targetTo;
    };
    // Sound farther away stays where the map puts it.
    const auto change = static_cast<double> (4 * distance) / std::min (1.0, last.ratio);
    if (2.0 * change < static_cast<double> (last.to - last.from))
        add (last.to - std::llround (change), last.targetTo - std::llround (change * last.ratio));
    add (last.to - distance, last.targetTo - distance);
    add (last.to, last.targetTo);
}

/** Unstretched parts shorter than this do not interrupt the stretcher. */
constexpr double minPlainSeconds = 1.0;

/** The copy from the first section on, in order and without gaps. */
std::vector<Section> sectionsOf (const StretchSettings& settings, std::int64_t sourceSamples, double sampleRate)
{
    if (settings.map.empty())
        return {{{{0, sourceSamples, 0, stretchedLength (sourceSamples, settings.timeRatio), settings.timeRatio}}}};

    const auto toSamples = [sampleRate] (double seconds)
    { return static_cast<std::int64_t> (std::llround (seconds * sampleRate)); };
    std::vector<Section> sections;
    for (std::size_t i = 1; i < settings.map.size(); ++i)
    {
        auto start = settings.map[i - 1];
        const auto& end = settings.map[i];
        const auto ratio = (end.target - start.target) / (end.source - start.source);
        if (start.target < 0.0)
            start = {start.source - start.target / ratio, 0.0};
        Part part;
        part.from = std::clamp<std::int64_t> (toSamples (start.source), 0, sourceSamples);
        part.to = i + 1 == settings.map.size() ? sourceSamples
                                               : std::clamp<std::int64_t> (toSamples (end.source), 0, sourceSamples);
        part.targetFrom = toSamples (start.target);
        part.targetTo = toSamples (end.target);
        part.ratio = ratio;
        if (part.to <= part.from || part.targetTo <= part.targetFrom)
            continue; // before target 0, or shorter than a sample
        const auto change = (end.target - start.target) - (end.source - start.source);
        const auto plainCopy = std::abs (change) * sampleRate < 0.5 && juce::exactlyEqual (settings.semitones, 0.0) &&
                               end.source - start.source >= minPlainSeconds;
        if (plainCopy && !sections.empty() && !sections.back().plainCopy)
            arriveAtJoin (sections.back().parts, JoinLengths (sampleRate));
        if (plainCopy || sections.empty() || sections.back().plainCopy)
            sections.push_back ({{}, plainCopy});
        sections.back().parts.push_back (part);
    }
    return sections;
}

/** Writes the sections of a copy one after the other and keeps the last samples to join the next one to. */
class JoinedOutput
{
public:
    JoinedOutput (juce::AudioFormatWriter& writerToUse, int channels, int samplesToKeep)
        : writer (writerToUse)
        , held (channels, samplesToKeep + blockSize)
        , capacity (samplesToKeep)
    {
    }

    /** What comes next starts with `count` samples that are crossfaded with the last ones; count <= numHeld(). */
    void crossfadeNext (int count)
    {
        fade = count;
        faded = 0;
    }

    /** The last samples: at least as many as the constructor was given, unless fewer were added. */
    [[nodiscard]] int numHeld() const noexcept { return numInHeld; }

    /** The last samples, silence before the first one. */
    [[nodiscard]] juce::AudioBuffer<float> last (int count) const
    {
        juce::AudioBuffer<float> samples (held.getNumChannels(), count);
        samples.clear();
        const auto known = std::min (count, numInHeld);
        for (int ch = 0; ch < held.getNumChannels(); ++ch)
            samples.copyFrom (ch, count - known, held, ch, numInHeld - known, known);
        return samples;
    }

    void replaceLast (const juce::AudioBuffer<float>& samples)
    {
        const auto known = std::min (samples.getNumSamples(), numInHeld);
        for (int ch = 0; ch < held.getNumChannels(); ++ch)
            held.copyFrom (ch, numInHeld - known, samples, ch, samples.getNumSamples() - known, known);
    }

    /** False if the file cannot be written. */
    bool add (const juce::AudioBuffer<float>& samples, int start, int count)
    {
        for (; faded < fade && count > 0; ++faded, ++start, --count)
        {
            const auto gain = static_cast<float> (faded + 1) / static_cast<float> (fade + 1);
            const auto position = numInHeld - fade + faded;
            for (int ch = 0; ch < held.getNumChannels(); ++ch)
                held.setSample (ch, position,
                                held.getSample (ch, position) * (1.0f - gain) + samples.getSample (ch, start) * gain);
        }
        while (count > 0)
        {
            const auto now = std::min (count, blockSize);
            for (int ch = 0; ch < held.getNumChannels(); ++ch)
                held.copyFrom (ch, numInHeld, samples, ch, start, now);
            numInHeld += now;
            start += now;
            count -= now;
            if (!write (numInHeld - capacity))
                return false;
        }
        return true;
    }

    bool finish() { return write (numInHeld) && writer.flush(); }

private:
    bool write (int count)
    {
        if (count <= 0)
            return true;
        if (!writer.writeFromAudioSampleBuffer (held, 0, count))
            return false;
        numInHeld -= count;
        for (int ch = 0; ch < held.getNumChannels(); ++ch)
            std::memmove (held.getWritePointer (ch), held.getReadPointer (ch, count),
                          sizeof (float) * static_cast<std::size_t> (numInHeld));
        return true;
    }

    juce::AudioFormatWriter& writer;
    juce::AudioBuffer<float> held;
    const int capacity;
    int numInHeld = 0, fade = 0, faded = 0;
};

/** The ratio that brings a stretcher from where it is to where the map wants it one step later. The step depends on
    the ratio as in R3Stretcher::calculateHop(); if that ever differs, the next step corrects the error. */
class RatioControl
{
public:
    RatioControl (const std::vector<Part>& partsToFollow, double sampleRate, double pitch)
        : parts (partsToFollow)
        , pitchScale (pitch)
        , minOut (powerOfTwo (sampleRate / 512.0))
        , maxOut (powerOfTwo (sampleRate / 128.0))
        , maxIn (powerOfTwo (sampleRate / 32.0))
    {
    }

    /** `source` and `target`: the middle of the stretcher's current frame. `source` must not decrease. */
    double next (double source, double target)
    {
        auto ratio = 1.0;
        for (int i = 0; i < 2; ++i)
        {
            const auto step = stepFor (ratio);
            if (source + step <= static_cast<double> (parts.front().from))
                return 1.0; // it plays the file as it is, with the phases of the file
            ratio = std::clamp ((targetAt (source + step) - target) / step, 0.02, 60.0);
        }
        // At exactly 1 the stretcher returns to the phases of the file at once, which is heard in a steady tone.
        constexpr double tooClose = 1.0e-6;
        return std::abs (ratio * pitchScale - 1.0) < tooClose ? (1.0 + tooClose) / pitchScale : ratio;
    }

private:
    static double powerOfTwo (double value) { return juce::nextPowerOfTwo (static_cast<int> (std::ceil (value))); }

    [[nodiscard]] double stepFor (double ratio) const
    {
        const auto effective = ratio * pitchScale;
        auto out = 256.0;
        if (effective > 1.5)
            out = std::exp2 (8.0 + 2.0 * std::log10 (effective - 0.5));
        else if (effective < 1.0)
            out = std::exp2 (8.0 + 2.0 * std::log10 (effective));
        return std::floor (std::clamp (std::clamp (out, minOut, maxOut) / effective, 1.0, maxIn));
    }

    [[nodiscard]] double targetAt (double source)
    {
        while (index + 1 < parts.size() && source >= static_cast<double> (parts[index + 1].from))
            ++index;
        const auto& part = parts[index];
        return static_cast<double> (part.targetFrom) + (source - static_cast<double> (part.from)) *
                                                           static_cast<double> (part.targetTo - part.targetFrom) /
                                                           static_cast<double> (part.to - part.from);
    }

    const std::vector<Part>& parts;
    const double pitchScale, minOut, maxOut, maxIn;
    std::size_t index = 0;
};

enum class SectionResult
{
    ok,
    cancelled,
    cannotRead,
    cannotWrite,
};

/** Makes the sections of the copy. */
class SectionRenderer
{
public:
    SectionRenderer (juce::AudioFormatReader& readerToUse, JoinedOutput& outputToUse, const JoinLengths& joinLengths,
                     double semitones, const std::atomic<bool>& cancelFlag, std::atomic<std::int64_t>& progress)
        : reader (readerToUse)
        , output (outputToUse)
        , lengths (joinLengths)
        , pitchScale (std::exp2 (semitones / 12.0))
        , cancel (cancelFlag)
        , samplesDone (progress)
        , input (static_cast<int> (readerToUse.numChannels), blockSize)
        , stretched (static_cast<int> (readerToUse.numChannels), blockSize)
    {
    }

    /** `before`: the section before this one, if any. */
    SectionResult render (const Section& section, const Section* before)
    {
        auto result = SectionResult::ok;
        if (section.plainCopy)
            result = copy (section.parts.front(), before);
        else if (section.parts.size() == 1 && before == nullptr && section.parts.front().from == 0 &&
                 section.parts.front().targetFrom == 0)
            result = stretchEvenly (section.parts.front());
        else
            result = stretch (section.parts, before);
        if (result == SectionResult::ok)
            samplesDone.store (section.parts.back().to, std::memory_order_relaxed);
        return result;
    }

private:
    SectionResult copy (const Part& part, const Section* before)
    {
        if (before != nullptr && !joinToFile (part, *before))
            return SectionResult::cannotRead;
        const auto total = part.targetTo - part.targetFrom;
        for (std::int64_t done = 0; done < total; done += blockSize)
        {
            if (cancel.load (std::memory_order_relaxed))
                return SectionResult::cancelled;
            const auto count = static_cast<int> (std::min<std::int64_t> (blockSize, total - done));
            if (!reader.read (&input, 0, count, part.from + done, true, true))
                return SectionResult::cannotRead;
            if (!output.add (input, 0, count))
                return SectionResult::cannotWrite;
        }
        return SectionResult::ok;
    }

    /** Lets the end of the stretched section `before` go over into what the file has before `part`. */
    bool joinToFile (const Part& part, const Section& before)
    {
        const auto length = before.parts.back().targetTo - before.parts.front().targetFrom;
        const auto& last = before.parts.back(); // from the join to the marker, see arriveAtJoin()
        const auto beforeMarker = static_cast<int> (
            std::min<std::int64_t> (std::min (last.to - last.from, last.targetTo - last.targetFrom), lengths.farthest));
        PhaseJoin join;
        join.window = lengths.window;
        join.fade = std::min (lengths.fade, 2 * (beforeMarker - std::min (lengths.margin, beforeMarker / 4)));
        // Nothing before the section's first marker must be changed.
        join.turn =
            static_cast<int> (std::clamp<std::int64_t> (length - beforeMarker - lengths.window / 2, 0, lengths.turn));
        join.at = lengths.total - beforeMarker;

        juce::AudioBuffer<float> file (input.getNumChannels(), lengths.total);
        if (!reader.read (&file, 0, lengths.total, part.from - lengths.total, true, true))
            return false;
        auto joined = output.last (lengths.total);
        joinInPhase (joined, file, join);
        output.replaceLast (joined);
        return true;
    }

    /** With one ratio for the whole file. */
    SectionResult stretchEvenly (const Part& part)
    {
        Stretcher stretcher (tuningRate(), static_cast<size_t> (reader.numChannels), std::make_shared<SilentLogger>(),
                             Stretcher::OptionProcessOffline | Stretcher::OptionEngineFiner, part.ratio, pitchScale);
        stretcher.setExpectedInputDuration (static_cast<size_t> (part.to));
        stretcher.setMaxProcessSize (static_cast<size_t> (blockSize));

        std::int64_t toSkip = 0;
        auto toWrite = part.targetTo;
        // The R3 engine needs no study pass: the ratio is constant and it knows the expected length.
        for (std::int64_t position = 0; position < part.to && toWrite > 0; position += blockSize)
        {
            if (cancel.load (std::memory_order_relaxed))
                return SectionResult::cancelled;
            const auto count = static_cast<int> (std::min<std::int64_t> (blockSize, part.to - position));
            if (!reader.read (&input, 0, count, position, true, true))
                return SectionResult::cannotRead;
            stretcher.process (input.getArrayOfReadPointers(), static_cast<size_t> (count),
                               position + count >= part.to);
            samplesDone.store (position + count, std::memory_order_relaxed);
            if (!writeAvailable (stretcher, toSkip, toWrite))
                return SectionResult::cannotWrite;
        }
        return addSilence (toWrite) ? SectionResult::ok : SectionResult::cannotWrite;
    }

    /** One stretcher for all parts, so the tones go on through the markers. Its ratio is set anew for every step (about
        5 ms), from where it is and where the map wants it to be, so that errors do not add up. */
    SectionResult stretch (const std::vector<Part>& parts, const Section* before)
    {
        const auto& first = parts.front();
        Stretcher stretcher (tuningRate(), static_cast<size_t> (reader.numChannels), std::make_shared<SilentLogger>(),
                             Stretcher::OptionProcessRealTime | Stretcher::OptionEngineFiner |
                                 (juce::exactlyEqual (pitchScale, 1.0) ? 0 : Stretcher::OptionPitchHighConsistency),
                             1.0, pitchScale);
        // In real-time mode the first frame begins with the first sample, and its middle is what sounds in the middle
        // of the first frame of the output.
        const auto half = static_cast<int> (stretcher.getPreferredStartPad());
        const auto window = 2 * half;
        const auto halfOut = half / pitchScale;
        stretcher.setMaxProcessSize (static_cast<size_t> (window));
        if (input.getNumSamples() < window)
            input.setSize (input.getNumChannels(), window);

        // It starts early, unstretched, to sound like the file when the first part begins.
        const auto feedStart = first.from - window - half;
        const auto outputStart = static_cast<double> (first.targetFrom) - window - halfOut;
        const auto fade = before == nullptr || !before->plainCopy ? 0 : lengths.intoStretch;
        output.crossfadeNext (fade);
        auto toSkip = first.targetFrom - fade - static_cast<std::int64_t> (std::llround (outputStart));
        auto toWrite = parts.back().targetTo - first.targetFrom + fade;

        RatioControl control (parts, reader.sampleRate, pitchScale);
        std::int64_t fed = 0, made = 0;
        while (toWrite > 0)
        {
            if (cancel.load (std::memory_order_relaxed))
                return SectionResult::cancelled;
            const auto needed = static_cast<int> (stretcher.getSamplesRequired());
            const auto middle = static_cast<double> (feedStart + fed + needed - half);
            stretcher.setTimeRatio (control.next (middle, outputStart + static_cast<double> (made) + halfOut));
            const auto count = std::clamp (needed, 1, window);
            if (!readForStretcher (feedStart + fed, count))
                return SectionResult::cannotRead;
            stretcher.process (input.getArrayOfReadPointers(), static_cast<size_t> (count), false);
            fed += count;
            made += std::max (0, stretcher.available());
            samplesDone.store (std::clamp (feedStart + fed - window, first.from, parts.back().to),
                               std::memory_order_relaxed);
            if (!writeAvailable (stretcher, toSkip, toWrite))
                return SectionResult::cannotWrite;
        }
        return SectionResult::ok;
    }

    /** Silence before and after the file. Digitally pure tones get noise at -100 dBFS, as 16-bit files have it: without
        any, the stretcher takes rounding errors for drums and interrupts the tones (ADR T-134-3). */
    bool readForStretcher (std::int64_t position, int count)
    {
        if (!reader.read (&input, 0, count, position, true, true))
            return false;
        constexpr float noise = 2.0e-5f;
        for (int ch = 0; ch < input.getNumChannels(); ++ch)
        {
            auto* const samples = input.getWritePointer (ch);
            for (int i = 0; i < count; ++i)
                if (!juce::exactlyEqual (samples[i], 0.0f))
                    samples[i] += noise * (2.0f * random.nextFloat() - 1.0f);
        }
        return true;
    }

    /** Takes all that the stretcher has ready, leaves out the first `toSkip` samples and writes `toWrite` at most. */
    bool writeAvailable (RubberBand::RubberBandStretcher& stretcher, std::int64_t& toSkip, std::int64_t& toWrite)
    {
        for (int ready = stretcher.available(); ready > 0; ready = stretcher.available())
        {
            const auto got = static_cast<int> (stretcher.retrieve (stretched.getArrayOfWritePointers(),
                                                                   static_cast<size_t> (std::min (ready, blockSize))));
            if (got <= 0)
                break;
            const auto skip = static_cast<int> (std::min<std::int64_t> (got, toSkip));
            toSkip -= skip;
            const auto use = static_cast<int> (std::min<std::int64_t> (got - skip, toWrite));
            if (use > 0 && !output.add (stretched, skip, use))
                return false;
            toWrite -= use;
        }
        return true;
    }

    /** Fills up to exactly the target length, so positions in the copy never depend on the stretcher's rounding. */
    bool addSilence (std::int64_t count)
    {
        stretched.clear();
        for (; count > 0; count -= blockSize)
            if (!output.add (stretched, 0, static_cast<int> (std::min<std::int64_t> (blockSize, count))))
                return false;
        return true;
    }

    using Stretcher = RubberBand::RubberBandStretcher;
    /** The rate only tunes the analysis; the library supports this range. */
    [[nodiscard]] size_t tuningRate() const
    {
        return static_cast<size_t> (std::llround (std::clamp (reader.sampleRate, 8000.0, 192000.0)));
    }

    juce::AudioFormatReader& reader;
    JoinedOutput& output;
    const JoinLengths& lengths;
    const double pitchScale;
    const std::atomic<bool>& cancel;
    std::atomic<std::int64_t>& samplesDone;
    juce::AudioBuffer<float> input, stretched;
    juce::Random random{134}; // the same noise every time
};

bool isValidMap (const std::vector<TimeMapPoint>& map)
{
    if (map.empty())
        return true;
    if (map.size() < 2 || !std::all_of (map.begin(), map.end(), [] (const auto& point)
                                        { return std::isfinite (point.source) && std::isfinite (point.target); }))
        return false;
    for (std::size_t i = 1; i < map.size(); ++i)
        if (!(map[i].source > map[i - 1].source && map[i].target > map[i - 1].target))
            return false;
    return map.back().target > 0.0;
}
} // namespace

std::int64_t stretchedLength (std::int64_t sourceSamples, double timeRatio) noexcept
{
    return static_cast<std::int64_t> (std::llround (static_cast<double> (sourceSamples) * timeRatio));
}

double stretchWork (const StretchSettings& settings, std::int64_t sourceSamples, double sampleRate)
{
    double work = 0.0;
    for (const auto& section : sectionsOf (settings, sourceSamples, sampleRate))
        for (const auto& part : section.parts)
        {
            // To raise the pitch, the audio is made that much longer and then played that much faster.
            const auto stretched = part.ratio * std::exp2 (settings.semitones / 12.0);
            if (!section.plainCopy)
                work += static_cast<double> (part.to - part.from) * std::max ({1.0, part.ratio, stretched});
        }
    return work;
}

StretchResult stretchAudioFile (const juce::File& source, const juce::File& destination,
                                const StretchSettings& settings, const std::atomic<bool>& cancel,
                                std::atomic<std::int64_t>& samplesDone)
{
    if (!(settings.timeRatio > 0.0) || !std::isfinite (settings.timeRatio) || !std::isfinite (settings.semitones) ||
        !isValidMap (settings.map))
        return failure ("Invalid stretch ratio");

    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    const std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (source));
    if (reader == nullptr || reader->numChannels == 0 || !(reader->sampleRate > 0.0))
        return failure ("Cannot read " + source.getFullPathName().toStdString());

    const auto channels = static_cast<int> (reader->numChannels);
    const auto sections =
        sectionsOf (settings, static_cast<std::int64_t> (reader->lengthInSamples), reader->sampleRate);
    const auto targetSamples = sections.empty() ? 0 : sections.back().parts.back().targetTo;

    const auto bytesNeeded = targetSamples * channels * static_cast<std::int64_t> (sizeof (float));
    const auto writeFailure = [bytesNeeded] (std::string message)
    {
        auto result = failure (std::move (message));
        result.writeFailed = true;
        result.bytesNeeded = bytesNeeded;
        return result;
    };
    if (const auto bytesFree = destination.getParentDirectory().getBytesFreeOnVolume();
        bytesFree > 0 && bytesNeeded > bytesFree)
        return writeFailure ("Not enough disk space for a stretched copy (" + std::to_string (bytesNeeded / 1000000) +
                             " MB needed)");

    juce::TemporaryFile temporary (destination, juce::TemporaryFile::useHiddenFile);
    auto writer = makeWriter (temporary.getFile(), reader->sampleRate, reader->numChannels);
    if (writer == nullptr)
        return writeFailure ("Cannot write " + destination.getFullPathName().toStdString());

    const JoinLengths lengths (reader->sampleRate);
    JoinedOutput output (*writer, channels, lengths.total);
    if (!sections.empty() && sections.front().parts.front().targetFrom > 0) // the source begins later
    {
        juce::AudioBuffer<float> silence (channels, blockSize);
        silence.clear();
        for (auto left = sections.front().parts.front().targetFrom; left > 0; left -= blockSize)
        {
            if (cancel.load (std::memory_order_relaxed))
                return cancelledResult();
            if (!output.add (silence, 0, static_cast<int> (std::min<std::int64_t> (blockSize, left))))
                return writeFailure ("Cannot write the stretched copy (disk full?)");
        }
    }

    SectionRenderer renderer (*reader, output, lengths, settings.semitones, cancel, samplesDone);
    const Section* before = nullptr;
    for (const auto& section : sections)
    {
        switch (renderer.render (section, before))
        {
        case SectionResult::ok:
            break;
        case SectionResult::cancelled:
            return cancelledResult();
        case SectionResult::cannotRead:
            return failure ("Cannot read " + source.getFullPathName().toStdString());
        case SectionResult::cannotWrite:
            return writeFailure ("Cannot write the stretched copy (disk full?)");
        }
        before = &section;
    }

    if (!output.finish())
        return writeFailure ("Cannot write the stretched copy (disk full?)");
    writer.reset(); // closes the file
    if (!temporary.overwriteTargetFileWithTemporary())
        return writeFailure ("Cannot write " + destination.getFullPathName().toStdString());

    StretchResult result;
    result.ok = true;
    return result;
}
} // namespace vibe::audio
