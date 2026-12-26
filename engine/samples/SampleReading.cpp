#include "vibe/samples/SampleReading.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <system_error>
#include <utility>

namespace vibe::samples
{
namespace
{
namespace fs = std::filesystem;

/** Source frames read at once. */
constexpr int chunkFrames = 8192;
/** The block size of renders. */
constexpr int playbackBlockFrames = 512;
constexpr int resamplerLatency = static_cast<int> (juce::LagrangeInterpolator::getBaseLatency());

/** The first frames from a new resampler, which are its latency. */
int framesToDrop (double ratio)
{
    return static_cast<int> (std::lround (resamplerLatency / ratio));
}

fs::path toPath (const juce::File& file)
{
#if JUCE_WINDOWS
    return fs::path (file.getFullPathName().toWideCharPointer());
#else
    return fs::path (file.getFullPathName().toStdString());
#endif
}

juce::File toFile (const fs::path& path)
{
#if JUCE_WINDOWS
    return juce::File (juce::String (path.wstring().c_str()));
#else
    const auto text = path.string();
    return juce::File (juce::String::fromUTF8 (text.data(), static_cast<int> (text.size())));
#endif
}

ReadFailure failure (ReadFailure::Kind kind, const std::string& what, const juce::File& file)
{
    return {kind, what + ": " + file.getFullPathName().toStdString()};
}

/** Whether a part of `path` is a link. */
bool hasLink (const fs::path& path)
{
    fs::path part;
    for (const auto& name : path)
    {
        part /= name;
        std::error_code error;
        const auto type = fs::symlink_status (part, error).type();
#ifdef _MSVC_STL_VERSION
        if (type == fs::file_type::junction)
            return true;
#endif
        if (type == fs::file_type::symlink)
            return true;
    }
    return false;
}

std::unique_ptr<juce::AudioFormatReader> openMp3 (const juce::File& file)
{
    auto stream = std::make_unique<juce::FileInputStream> (file);
    if (!stream->openedOk())
        return nullptr;
    // Buffered: JUCE's decoder looks for the first frame byte by byte.
    auto buffered = std::make_unique<juce::BufferedInputStream> (stream.release(), 32768, true);
    juce::MP3AudioFormat format;
    return std::unique_ptr<juce::AudioFormatReader> (format.createReaderFor (buffered.release(), true));
}
} // namespace

std::optional<juce::File> realFileInside (const juce::File& file, const std::vector<juce::File>& folders)
{
    std::error_code error;
    // "Weakly": a missing file outside looks the same to the caller as one that is there.
    const auto real = fs::weakly_canonical (toPath (file), error);
    if (error || hasLink (real)) // a link that is left leads to something that is missing, perhaps outside
        return std::nullopt;
    for (const auto& folder : folders)
    {
        const auto root = fs::canonical (toPath (folder), error);
        if (error)
            continue;
        // Whole names are compared, so "/a/kicks2" is not inside "/a/kicks". A root like "D:\" has no name at its end.
        const auto end = std::mismatch (root.begin(), root.end(), real.begin(), real.end());
        if (end.first == root.end() && end.second != real.end())
            return toFile (real);
    }
    return std::nullopt;
}

std::variant<std::unique_ptr<juce::AudioFormatReader>, ReadFailure> openAudioFile (const FileRequest& request)
{
    auto file = request.file;
    if (request.onlyInside)
    {
        const auto real = realFileInside (file, *request.onlyInside);
        if (!real)
            return failure (ReadFailure::Kind::notAllowed,
                            "This read-only connection may only read files in the user's sample folders, and this path "
                            "leads out of them",
                            file);
        file = *real; // not the path again: its links could lead somewhere else by now
    }
    else
    {
        // On Windows juce::File gives the size of a link, 0, instead of that of the file.
        std::error_code error;
        if (const auto real = fs::canonical (toPath (file), error); !error)
            file = toFile (real);
    }

    std::error_code error;
    const auto status = fs::status (toPath (file), error);
    if (!fs::exists (status))
        return failure (ReadFailure::Kind::notFound, "Audio file does not exist", request.file);
    // Opening a pipe could wait forever.
    if (!fs::is_regular_file (status))
        return failure (ReadFailure::Kind::unsupported, "Not an audio file", request.file);
    if (const juce::FileInputStream stream (file); !stream.openedOk())
        return failure (ReadFailure::Kind::ioError, "Cannot read the audio file", request.file);

    auto reader = model::createAudioFileReader (file);
    if (reader == nullptr && file.hasFileExtension ("mp3"))
        reader = openMp3 (file);
    if (reader == nullptr || !(reader->sampleRate > 0.0) || reader->numChannels == 0 || reader->lengthInSamples <= 0)
        return failure (ReadFailure::Kind::unsupported, "Not a readable WAV, AIFF, FLAC or MP3 file", request.file);
    return reader;
}

StereoReader::StereoReader (std::unique_ptr<juce::AudioFormatReader> file, double targetRate, Resampling resampling,
                            double startSeconds)
    : reader (std::move (file))
    , rate (targetRate)
    , ratio (reader->sampleRate / targetRate)
    , mode (resampling)
    , start (std::max (0.0, startSeconds))
{
    const auto seconds = static_cast<double> (reader->lengthInSamples) / reader->sampleRate - start;
    remaining = std::max<std::int64_t> (0, static_cast<std::int64_t> (std::ceil (seconds * rate - 1.0e-6)));
    // The first block also has the frames in which the resampler gets going, which are dropped.
    const auto longest = playbackBlockFrames + framesToDrop (ratio);
    block.setSize (2, longest);
    source.setSize (2, static_cast<int> (std::ceil (longest * ratio)) + 8 + chunkFrames);
    sourceStart = sourceEnd = nextFileFrame = fileFrameAt (start);
}

std::int64_t StereoReader::fileFrameAt (double seconds) const
{
    return static_cast<std::int64_t> (seconds * reader->sampleRate + 0.5);
}

void StereoReader::fetch (std::int64_t from, std::int64_t to)
{
    if (from >= sourceStart && to <= sourceEnd)
        return;
    const auto kept = static_cast<int> (std::max<std::int64_t> (0, sourceEnd - from));
    for (int channel = 0; channel < 2 && kept > 0; ++channel)
    {
        auto* const samples = source.getWritePointer (channel);
        std::copy_n (samples + (from - sourceStart), kept, samples);
    }
    sourceStart = from;
    const auto position = from + kept;
    const auto frames = source.getNumSamples() - kept;
    sourceEnd = position + frames;
    source.clear (kept, frames);
    const auto count = static_cast<int> (std::clamp<std::int64_t> (reader->lengthInSamples - position, 0, frames));
    if (count == 0)
        return;

    float* channels[] = {source.getWritePointer (0, kept), source.getWritePointer (1, kept)};
    const auto numChannels = std::min (2, static_cast<int> (reader->numChannels));
    if (!reader->read (channels, numChannels, position, count))
        readFailed = true;
    else if (numChannels == 1)
        source.copyFrom (1, kept, source, 0, kept, count);
}

int StereoReader::resample (std::int64_t from, double blockRatio, int frames)
{
    fetch (from, from + static_cast<std::int64_t> (std::ceil (frames * blockRatio)) + 2);
    int used = 0;
    for (int channel = 0; channel < 2; ++channel)
        used = resamplers[channel].process (blockRatio,
                                            source.getReadPointer (channel, static_cast<int> (from - sourceStart)),
                                            block.getWritePointer (channel), frames);
    return used;
}

void StereoReader::makeBlock()
{
    const bool isFirst = blocksMade == 0;
    const auto drop = isFirst ? framesToDrop (ratio) : 0;
    const auto frames = playbackBlockFrames + drop;
    if (mode == Resampling::continuous)
    {
        nextFileFrame += resample (nextFileFrame, ratio, frames);
    }
    else
    {
        // After the first block the file is read ahead by the latency, counted in frames of the output.
        const auto seconds = start + static_cast<double> (blocksMade * playbackBlockFrames) / rate;
        const auto from = fileFrameAt (isFirst ? seconds : seconds + resamplerLatency / rate);
        const auto fileFrames = static_cast<int> (playbackBlockFrames * ratio + 0.5) + (isFirst ? resamplerLatency : 0);
        resample (from, static_cast<double> (fileFrames) / frames, frames);
    }
    ++blocksMade;
    blockUsed = drop;
    blockEnd = frames;
}

int StereoReader::read (float* left, float* right, int frames)
{
    float* const outputs[] = {left, right};
    int done = 0;
    while (done < frames && remaining > 0)
    {
        if (blockUsed == blockEnd)
            makeBlock();
        if (readFailed)
            break;
        const auto count = static_cast<int> (std::min<std::int64_t> ({frames - done, blockEnd - blockUsed, remaining}));
        for (int channel = 0; channel < 2; ++channel)
            std::copy_n (block.getReadPointer (channel, blockUsed), count, outputs[channel] + done);
        blockUsed += count;
        done += count;
        remaining -= count;
    }
    return done;
}

std::variant<FilePeaks, ReadFailure> readFilePeaks (const FileRequest& request, int points,
                                                    const std::atomic<bool>& cancel)
{
    auto opened = openAudioFile (request);
    if (auto* const problem = std::get_if<ReadFailure> (&opened))
        return std::move (*problem);
    const auto reader = std::move (std::get<std::unique_ptr<juce::AudioFormatReader>> (opened));

    const std::int64_t length = reader->lengthInSamples;
    const auto channels = std::min (2, static_cast<int> (reader->numChannels));
    FilePeaks peaks;
    peaks.lengthSeconds = static_cast<double> (length) / reader->sampleRate;
    peaks.minima.assign (static_cast<std::size_t> (channels), {});
    peaks.maxima.assign (static_cast<std::size_t> (channels), {});

    juce::AudioBuffer<float> chunk (channels, chunkFrames * 4);
    std::int64_t chunkStart = 0;
    std::int64_t chunkEnd = 0;
    for (std::int64_t point = 0; point < points; ++point)
    {
        // At least one sample each, also when there are more points than samples.
        const auto from = std::min<std::int64_t> (point * length / points, length - 1);
        const auto to = std::max<std::int64_t> (from + 1, (point + 1) * length / points);
        std::vector<juce::Range<float>> ranges (static_cast<std::size_t> (channels));
        for (auto position = from; position < to;)
        {
            if (cancel)
                return failure (ReadFailure::Kind::ioError, "Cancelled", request.file);
            if (position >= chunkEnd)
            {
                chunkStart = position;
                chunkEnd = std::min (length, position + chunk.getNumSamples());
                if (!reader->read (chunk.getArrayOfWritePointers(), channels, chunkStart,
                                   static_cast<int> (chunkEnd - chunkStart)))
                    return failure (ReadFailure::Kind::ioError, "Cannot read the audio file", request.file);
            }
            const auto count = std::min (to, chunkEnd) - position;
            for (int channel = 0; channel < channels; ++channel)
            {
                const auto range = juce::FloatVectorOperations::findMinAndMax (
                    chunk.getReadPointer (channel, static_cast<int> (position - chunkStart)), static_cast<int> (count));
                auto& all = ranges[static_cast<std::size_t> (channel)];
                all = position == from ? range : all.getUnionWith (range);
            }
            position += count;
        }
        for (std::size_t channel = 0; channel < ranges.size(); ++channel)
        {
            const auto finite = [] (float value) { return std::isfinite (value) ? value : 0.0f; };
            peaks.minima[channel].push_back (finite (ranges[channel].getStart()));
            peaks.maxima[channel].push_back (finite (ranges[channel].getEnd()));
        }
    }
    return peaks;
}
} // namespace vibe::samples
