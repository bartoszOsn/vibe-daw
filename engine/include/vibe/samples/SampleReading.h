#pragma once

#include "vibe/model/AudioFiles.h"

#include <juce_audio_formats/juce_audio_formats.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace vibe::samples
{
/**
    T-149: reading audio files that belong to no project (samples.startPreview, samples.getPeaks, analysis.analyzeFile).
    Everything here waits for the disk: not on the message or the audio thread.
*/

/** What a client asked to read. */
struct FileRequest
{
    juce::File file;
    /** Set for clients that may only read inside these folders (read-only connections). */
    std::optional<std::vector<juce::File>> onlyInside;
};

/** Why a file cannot be read. */
struct ReadFailure
{
    enum class Kind
    {
        notFound,
        notAllowed,  ///< it is not inside FileRequest::onlyInside once its links are followed
        unsupported, ///< not a readable audio file
        ioError
    };
    Kind kind = Kind::ioError;
    std::string message;
};

/** The file behind `file` with all links followed, if that is inside one of `folders` (likewise). nullopt otherwise,
    whether or not anything is there; so also for a link whose target is missing. Text that names a file inside the
   folders is not enough: a link in them may lead to any place of the disk. */
[[nodiscard]] std::optional<juce::File> realFileInside (const juce::File& file, const std::vector<juce::File>& folders);

/** Opens a WAV, AIFF, FLAC or MP3 file with at least one sample. */
[[nodiscard]] std::variant<std::unique_ptr<juce::AudioFormatReader>, ReadFailure>
openAudioFile (const FileRequest& request);

/** Reads an audio file as stereo at another sample rate, as a clip in a project does: a mono file on both sides, the
    first two channels of others, resampled with juce::LagrangeInterpolator. */
class StereoReader final
{
public:
    enum class Resampling
    {
        continuous, ///< for listening
        /** For measuring: sample by sample what a render of a clip has. Tracktion resamples every block of 512 frames
            on its own (LagrangeResamplerReader in tracktion_WaveNode.cpp) and rounds its length and its place in the
            file to whole source frames. That moves peaks and adds a little noise, so it changes the levels. */
        asClip
    };

    /** Starts at `startSeconds` of the file. */
    StereoReader (std::unique_ptr<juce::AudioFormatReader> source, double targetRate, Resampling resampling,
                  double startSeconds = 0.0);

    /** Writes the next `frames` frames and returns how many there were; fewer at the end or after a read error. */
    int read (float* left, float* right, int frames);
    [[nodiscard]] bool failed() const noexcept { return readFailed; }

private:
    /** Makes the next `block`. */
    void makeBlock();
    /** Resamples to the first `frames` frames of `block`, from file frame `from` on. Returns the file frames used. */
    int resample (std::int64_t from, double ratio, int frames);
    /** Makes sure that `source` has the frames [from, to) of the file; silence outside of it. */
    void fetch (std::int64_t from, std::int64_t to);
    [[nodiscard]] std::int64_t fileFrameAt (double seconds) const;

    const std::unique_ptr<juce::AudioFormatReader> reader;
    const double rate;
    const double ratio; ///< file frames per frame
    const Resampling mode;
    const double start;         ///< in seconds
    std::int64_t remaining = 0; ///< frames to return

    juce::AudioBuffer<float> source;
    std::int64_t sourceStart = 0, sourceEnd = 0; ///< the frames of the file in `source`
    juce::LagrangeInterpolator resamplers[2];
    juce::AudioBuffer<float> block;
    std::int64_t blocksMade = 0;
    std::int64_t nextFileFrame = 0;  ///< Resampling::continuous only
    int blockUsed = 0, blockEnd = 0; ///< the part of `block` that was not returned yet
    bool readFailed = false;
};

/** The lowest and highest value of `points` equal parts of a file. */
struct FilePeaks
{
    double lengthSeconds = 0.0;
    std::vector<std::vector<float>> minima; ///< [channel][point], at most two channels
    std::vector<std::vector<float>> maxima;
};

/** Stops early, with any result, once `cancel` is true. */
[[nodiscard]] std::variant<FilePeaks, ReadFailure> readFilePeaks (const FileRequest& request, int points,
                                                                  const std::atomic<bool>& cancel);
} // namespace vibe::samples
