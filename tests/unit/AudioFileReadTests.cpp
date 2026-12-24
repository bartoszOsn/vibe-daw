// T-123: nothing plays that was not read from an audio file: not while a file is not open yet (the first milliseconds
// of its first playback), not around the start and the end of a clip, and not in the resampler. Unpatched, Tracktion
// left samples unwritten and played whatever the memory held, up to +173 dBFS (cmake/Dependencies.cmake; every reader
// is listed in docs/decisions/T-123.md).

#include "support/AudioFixtures.h"
#include "support/TestEngine.h"
#include "vibe/analysis/OfflineRender.h"
#include "vibe/commands/CommandDispatcher.h"

// Not part of Tracktion's public header; the order matters.
// clang-format off
#include <tracktion_graph/tracktion_graph.h>
#include <tracktion_engine/playback/graph/tracktion_TracktionEngineNode.h>
#include <tracktion_engine/playback/graph/tracktion_SpeedRampWaveNode.h>
#include <tracktion_engine/playback/graph/tracktion_WaveNode.h>
// clang-format on

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <memory>
#include <string>
#include <thread>

using nlohmann::json;
using vibe::test::pumpMessageLoop;

namespace
{
constexpr double fileRate = 48000.0;

/** Reads as a stereo clip does, without waiting, into a buffer with old content. */
void checkFailedReadIsSilent (tracktion::AudioFileCache::Reader& reader, tracktion::SampleCount position)
{
    const auto stereo = juce::AudioChannelSet::stereo();
    juce::AudioBuffer<float> buffer (2, 600);
    for (int ch = 0; ch < 2; ++ch)
        juce::FloatVectorOperations::fill (buffer.getWritePointer (ch), 1.0e9f, buffer.getNumSamples());

    reader.setReadPosition (position);
    REQUIRE_FALSE (reader.readSamples (512, buffer, stereo, 50, stereo, 0));
    for (int ch = 0; ch < 2; ++ch)
    {
        CAPTURE (ch);
        CHECK (buffer.getMagnitude (ch, 50, 512) <= 0.0f);
        CHECK (buffer.getSample (ch, 49) > 9.0e8f); // nothing outside the range is touched
        CHECK (buffer.getSample (ch, 562) > 9.0e8f);
    }
}

/** Deletes a file that Tracktion may have mapped (Windows refuses while it is). */
bool deleteMappedFile (tracktion::Engine& engine, const juce::File& file)
{
    for (int i = 0; i < 100; ++i)
    {
        engine.getAudioFileManager().releaseFile (tracktion::AudioFile (engine, file));
        if (file.deleteFile())
        {
            engine.getAudioFileManager().releaseFile (tracktion::AudioFile (engine, file));
            return true;
        }
        std::this_thread::sleep_for (std::chrono::milliseconds (10));
    }
    return false;
}

/** A reader as FLAC clips use it. */
tracktion::AudioFileCache::Reader::Ptr readerFor (tracktion::Engine& engine,
                                                  const std::shared_ptr<tracktion::BufferedAudioReader>& buffered)
{
    auto reader = engine.getAudioFileManager().cache.createFallbackReader (
        [&buffered] (juce::TimeSliceThread&, int) -> std::unique_ptr<tracktion::FallbackReader>
        { return std::make_unique<tracktion::BufferedFileReaderWrapper> (buffered); });
    REQUIRE (reader != nullptr);
    return reader;
}

std::shared_ptr<tracktion::BufferedAudioReader> bufferedFlac (const juce::File& path, juce::TimeSliceThread& thread)
{
    juce::FlacAudioFormat flac;
    std::unique_ptr<juce::AudioFormatReader> source (flac.createReaderFor (path.createInputStream().release(), true));
    REQUIRE (source != nullptr);
    return std::make_shared<tracktion::BufferedAudioReader> (std::move (source), thread);
}

/** Every sample differs from its neighbours and from the other channel, and none is silent. */
juce::AudioBuffer<float> ramp (int channels, int length)
{
    juce::AudioBuffer<float> buffer (channels, length);
    for (int ch = 0; ch < channels; ++ch)
        for (int i = 0; i < length; ++i)
            buffer.setSample (ch, i, (ch == 0 ? 0.25f : -0.25f) * (1.0f + static_cast<float> (i % 997) / 997.0f));
    return buffer;
}

/** A project with one audio track that has one imported clip. */
struct ClipFixture
{
    vibe::test::TestEngine testEngine;
    vibe::commands::CommandDispatcher dispatcher{testEngine.engine()};

    ClipFixture (vibe::AudioDeviceMode mode, const juce::AudioBuffer<float>& audio, const std::string& format,
                 double start)
        : testEngine (mode)
    {
        const auto path = testEngine.tempDir().file ("Clip." + juce::String (format));
        juce::FlacAudioFormat flac;
        juce::WavAudioFormat wav;
        auto& audioFormat = format == "flac" ? static_cast<juce::AudioFormat&> (flac) : wav;
        REQUIRE (vibe::test::writeAudioFile (audioFormat, path, audio, fileRate));
        run ("project.new");
        const auto track = run ("track.create", {{"kind", "audio"}}).at ("track").at ("id");
        run ("clip.importAudio",
             {{"trackId", track}, {"filePath", path.getFullPathName().toStdString()}, {"start", start}});
    }

    json run (std::string_view method, const json& params = json::object())
    {
        const auto result = dispatcher.dispatch (method, params);
        INFO (std::string (method) << " " << params.dump() << " -> " << result.toJson().dump());
        REQUIRE (result.ok());
        pumpMessageLoop (5);
        return result.value();
    }

    /** The first `seconds` of the master. */
    juce::AudioBuffer<float> render (double seconds)
    {
        const auto file = testEngine.tempDir().file ("render.wav");
        vibe::RenderOptions options;
        options.sampleRate = fileRate;
        options.blockSize = 512;
        options.bitDepth = 32;
        const tracktion::TimeRange range (tracktion::TimePosition(), tracktion::TimePosition::fromSeconds (seconds));
        const auto result = vibe::renderToWav (*dispatcher.context().project(), range, file, options);
        INFO (result.error);
        REQUIRE (result.ok);
        juce::AudioFormatManager formats;
        formats.registerBasicFormats();
        const std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (file));
        REQUIRE (reader != nullptr);
        juce::AudioBuffer<float> buffer (2, static_cast<int> (reader->lengthInSamples));
        REQUIRE (reader->read (&buffer, 0, buffer.getNumSamples(), 0, true, true));
        return buffer;
    }
};
} // namespace

TEST_CASE ("T-123 AC2 reading a WAV file that is not open gives silence in both channels", "[audio-file-read]")
{
    const auto channels = GENERATE (1, 2);
    const auto bitDepth = GENERATE (16, 24, 32);
    CAPTURE (channels, bitDepth);
    vibe::test::TestEngine testEngine;
    auto& engine = testEngine.engine();
    const auto wav = testEngine.tempDir().file ("Sine.wav");
    REQUIRE (
        vibe::test::writeWav (wav, vibe::test::sineBuffer (1.0, 440.0, fileRate, channels, 0.25f), fileRate, bitDepth));

    // Tracktion knows the file (its info is cached), but cannot open it: the state before its cache thread has done so.
    const tracktion::AudioFile file (engine, wav);
    REQUIRE (file.getInfo().numChannels == channels);
    REQUIRE (wav.deleteFile());
    const auto reader = engine.getAudioFileManager().cache.createReader (file);
    REQUIRE (reader != nullptr);
    checkFailedReadIsSilent (*reader, 1000);
}

TEST_CASE ("T-123 AC2 reading a part of a FLAC file that is not decompressed gives silence in both channels",
           "[audio-file-read]")
{
    const auto channels = GENERATE (1, 2);
    CAPTURE (channels);
    vibe::test::TestEngine testEngine;
    const auto path = testEngine.tempDir().file ("Sine.flac");
    juce::FlacAudioFormat flac;
    REQUIRE (vibe::test::writeAudioFile (flac, path, vibe::test::sineBuffer (3.0, 440.0, fileRate, channels, 0.25f),
                                         fileRate));

    juce::TimeSliceThread notStarted ("never decompresses more than the first chunk");
    const auto reader = readerFor (testEngine.engine(), bufferedFlac (path, notStarted));
    checkFailedReadIsSilent (*reader, 65536 - 100); // only the start of the request is there
    checkFailedReadIsSilent (*reader, 100000);
}

TEST_CASE ("T-123 AC2 a clip on a track without a group is silent until its file opens, then plays at its level",
           "[audio-file-read][meters][realtime]")
{
    vibe::test::TestEngine testEngine (vibe::AudioDeviceMode::nullRealtime);
    auto& engine = testEngine.engine();
    vibe::commands::CommandDispatcher dispatcher (engine);
    const auto run = [&dispatcher] (std::string_view method, const json& params = json::object())
    {
        const auto result = dispatcher.dispatch (method, params);
        INFO (std::string (method) << " " << params.dump() << " -> " << result.toJson().dump());
        REQUIRE (result.ok());
        pumpMessageLoop (5);
        return result.value();
    };
    run ("project.new");
    const auto track = run ("track.create", {{"kind", "audio"}}).at ("track").at ("id");
    const auto source = testEngine.tempDir().file ("Sine.wav");
    REQUIRE (vibe::test::writeWav (source, vibe::test::sineBuffer (20.0, 440.0, fileRate, 1, 0.25f), fileRate, 32));
    run ("clip.importAudio", {{"trackId", track}, {"filePath", source.getFullPathName().toStdString()}, {"start", 0}});

    // The file the clip plays (a copy of the imported one, or a link to it).
    auto& edit = dispatcher.context().project()->edit();
    juce::File played;
    for (auto* audioTrack : tracktion::getAudioTracks (edit))
        for (auto* item : audioTrack->getClips())
            if (auto* wave = dynamic_cast<tracktion::WaveAudioClip*> (item))
                played = wave->getPlaybackFile().getFile();
    REQUIRE (played.existsAsFile());
    const auto kept = testEngine.tempDir().file ("Kept.wav");
    REQUIRE (played.copyFileTo (kept));
    REQUIRE (deleteMappedFile (engine, played));

    const auto loudestFor = [&] (int milliseconds)
    {
        double loudest = -1000.0;
        for (int waited = 0; waited < milliseconds; waited += 20)
        {
            pumpMessageLoop (20);
            loudest = std::max (loudest, run ("mixer.getMeters").at ("tracks").at (0).at ("peakDb").get<double>());
        }
        return loudest;
    };
    vibe::test::fillScratchBuffersWithNoise();
    run ("transport.play");
    CHECK (loudestFor (500) < -100.0);

    // The file can be opened now.
    REQUIRE (kept.copyFileTo (played));
    engine.getAudioFileManager().validateFile (tracktion::AudioFile (engine, played), false);
    double loudest = -1000.0;
    for (int i = 0; i < 50 && loudest < -12.34; ++i)
        loudest = std::max (loudest, loudestFor (200));
    CHECK (loudest >= -12.34);
    loudest = std::max (loudest, loudestFor (500));
    CHECK (loudest <= -11.7);
    run ("transport.stop");
}

TEST_CASE ("T-123 AC2 a read across the start or the end of a file puts its samples in place, silence around them",
           "[audio-file-read]")
{
    const auto channels = GENERATE (1, 2);
    const auto isFlac = GENERATE (true, false);
    // Across the start, across the end, across both, and outside the file on either side.
    const auto [length, position] = GENERATE (std::pair{3000, -100}, std::pair{3000, 2900}, std::pair{300, -100},
                                              std::pair{3000, -512}, std::pair{3000, 3000}, std::pair{3000, 4000});
    CAPTURE (channels, isFlac, length, position);
    vibe::test::TestEngine testEngine;
    auto& engine = testEngine.engine();
    const auto audio = ramp (channels, length);
    juce::FlacAudioFormat flac;
    juce::WavAudioFormat wav;
    const auto path = testEngine.tempDir().file (isFlac ? "Ramp.flac" : "Ramp.wav");
    auto& audioFormat = isFlac ? static_cast<juce::AudioFormat&> (flac) : wav;
    REQUIRE (vibe::test::writeAudioFile (audioFormat, path, audio, fileRate));

    juce::TimeSliceThread notStarted ("the whole file is in the first chunk");
    const auto reader = isFlac ? readerFor (engine, bufferedFlac (path, notStarted))
                               : engine.getAudioFileManager().cache.createReader (tracktion::AudioFile (engine, path));
    REQUIRE (reader != nullptr);

    constexpr int offset = 50;
    constexpr int numSamples = 512;
    const auto stereo = juce::AudioChannelSet::stereo();
    juce::AudioBuffer<float> buffer (2, 600);
    for (int ch = 0; ch < 2; ++ch)
        juce::FloatVectorOperations::fill (buffer.getWritePointer (ch), 1.0e9f, buffer.getNumSamples());
    reader->setReadPosition (position);
    REQUIRE (reader->readSamples (numSamples, buffer, stereo, offset, stereo, 5000));

    for (int ch = 0; ch < 2; ++ch)
        for (int i = 0; i < buffer.getNumSamples(); ++i)
        {
            CAPTURE (ch, i);
            const auto inFile = position + i - offset;
            if (i < offset || i >= offset + numSamples)
                REQUIRE (buffer.getSample (ch, i) > 9.0e8f); // not touched
            else if (inFile < 0 || inFile >= length)
                REQUIRE (std::abs (buffer.getSample (ch, i)) <= 0.0f);
            else
                REQUIRE (std::abs (buffer.getSample (ch, i) - audio.getSample (std::min (ch, channels - 1), inFile)) <
                         1.0e-4f);
        }
}

TEST_CASE ("T-123 a decompressed file has silence in channels it does not have", "[audio-file-read]")
{
    vibe::test::TestEngine testEngine;
    const auto path = testEngine.tempDir().file ("Mono.flac");
    juce::FlacAudioFormat flac;
    const auto audio = ramp (1, 3000);
    REQUIRE (vibe::test::writeAudioFile (flac, path, audio, fileRate));
    juce::TimeSliceThread notStarted ("the whole file is in the first chunk");
    juce::AudioBuffer<float> buffer (2, 600);
    for (int ch = 0; ch < 2; ++ch)
        juce::FloatVectorOperations::fill (buffer.getWritePointer (ch), 1.0e9f, buffer.getNumSamples());
    REQUIRE (bufferedFlac (path, notStarted)
                 ->readSamples (reinterpret_cast<int* const*> (buffer.getArrayOfWritePointers()), 2, 50, 0, 512));
    CHECK (std::abs (buffer.getSample (0, 50) - audio.getSample (0, 0)) < 1.0e-4f);
    CHECK (buffer.getMagnitude (1, 50, 512) <= 0.0f);
    CHECK (buffer.getSample (1, 49) > 9.0e8f);
    CHECK (buffer.getSample (1, 562) > 9.0e8f);
}

TEST_CASE ("T-123 AC2 a FLAC clip off the audio block grid renders the same samples as the WAV clip",
           "[audio-file-read][render]")
{
    const auto channels = GENERATE (1, 2);
    CAPTURE (channels);
    // Beat 1 at 120 BPM is sample 24000: 448 samples into a block of 512. The clip also ends inside a block.
    constexpr int clipStart = 24000;
    const auto audio = ramp (channels, 12000);
    const auto render = [&] (const char* format)
    {
        ClipFixture f (vibe::AudioDeviceMode::none, audio, format, 1.0);
        vibe::test::fillScratchBuffersWithNoise();
        return f.render (1.0);
    };
    const auto flac = render ("flac");
    const auto wav = render ("wav");
    REQUIRE (flac.getNumSamples() == wav.getNumSamples());
    CHECK (wav.getMagnitude (0, clipStart) <= 0.0f);
    CHECK (std::abs (wav.getSample (0, clipStart)) > 0.01f); // the first sample of the clip
    for (int ch = 0; ch < 2; ++ch)
        for (int i = 0; i < flac.getNumSamples(); ++i)
        {
            CAPTURE (ch, i);
            REQUIRE (std::abs (flac.getSample (ch, i) - wav.getSample (ch, i)) < 1.0e-6f);
        }
}

TEST_CASE ("T-123 AC2 a FLAC clip off the audio block grid plays at its level, without a burst at its start",
           "[audio-file-read][meters][realtime]")
{
    const auto channels = GENERATE (1, 2);
    CAPTURE (channels);
    // Beat 1 is sample 24000: 192 samples into a block of the null device (256).
    ClipFixture f (vibe::AudioDeviceMode::nullRealtime, vibe::test::sineBuffer (20.0, 440.0, fileRate, channels, 0.25f),
                   "flac", 1.0);
    vibe::test::fillScratchBuffersWithNoise();
    f.run ("transport.play");
    double loudest = -1000.0;
    int readingsAfterTheStart = 0;
    for (int i = 0; i < 500 && readingsAfterTheStart < 25; ++i)
    {
        pumpMessageLoop (20);
        loudest = std::max (loudest, f.run ("mixer.getMeters").at ("tracks").at (0).at ("peakDb").get<double>());
        if (loudest >= -12.34)
            ++readingsAfterTheStart;
    }
    f.run ("transport.stop");
    CHECK (readingsAfterTheStart == 25);
    CHECK (loudest <= -11.7);
}

TEST_CASE ("T-123 the resampler uses only samples that were read when the block size changes", "[audio-file-read]")
{
    // The end of a transport loop leaves blocks of a few samples between full ones. The file is constant, so every
    // sample that is not its level was not read from it.
    const auto rate = GENERATE (48000.0, 88200.0, 96000.0, 22050.0, 8000.0);
    CAPTURE (rate);
    constexpr double deviceRate = 44100.0;
    constexpr int maxBlock = 512;
    constexpr float level = 0.25f;
    vibe::test::TestEngine testEngine;
    auto& engine = testEngine.engine();
    const auto wav = testEngine.tempDir().file ("Constant.wav");
    juce::AudioBuffer<float> audio (1, static_cast<int> (4.0 * rate));
    juce::FloatVectorOperations::fill (audio.getWritePointer (0), level, audio.getNumSamples());
    REQUIRE (vibe::test::writeWav (wav, audio, rate, 32));

    tracktion::graph::PlayHead playHead;
    tracktion::graph::PlayHeadState playHeadState (playHead);
    tracktion::ProcessState processState (playHeadState);
    const auto stereo = juce::AudioChannelSet::stereo();
    const tracktion::TimeRange clipRange (tracktion::TimePosition(), tracktion::TimePosition::fromSeconds (4.0));
    tracktion::WaveNodeRealTime node (tracktion::AudioFile (engine, wav), clipRange, {}, {}, {}, 1.0, stereo, stereo,
                                      processState, tracktion::EditItemID::fromRawID (123), true);
    tracktion::graph::NodeGraph graph;
    tracktion::graph::Node& processor = node;
    node.initialise ({deviceRate, maxBlock, graph});
    playHead.play ({0, static_cast<std::int64_t> (4.0 * deviceRate)}, false);

    std::int64_t position = 0;
    for (int round = 0; round < 10; ++round)
        for (const int shortBlock : {1, 2, 3, 4, 5, 6, 7, 64})
            for (const int numSamples : {maxBlock - round, shortBlock})
            {
                CAPTURE (position, numSamples);
                vibe::test::fillScratchBuffersWithNoise();
                const juce::Range<std::int64_t> range (position, position + numSamples);
                processState.update (deviceRate, range, tracktion::ProcessState::UpdateContinuityFlags::yes);
                node.prepareForNextBlock (range);
                processor.process (static_cast<choc::buffer::FrameCount> (numSamples), range);
                const auto output = node.getProcessedOutput().audio;
                REQUIRE (output.getNumFrames() == static_cast<choc::buffer::FrameCount> (numSamples));
                // The resampler starts from silence: its first samples rise to the level.
                for (int i = position == 0 ? 16 : 0; i < numSamples; ++i)
                    for (choc::buffer::ChannelCount ch = 0; ch < 2; ++ch)
                    {
                        CAPTURE (i, ch);
                        REQUIRE (std::abs (output.getSample (ch, static_cast<choc::buffer::FrameCount> (i)) - level) <
                                 1.0e-4f);
                    }
                position += numSamples;
            }
}
