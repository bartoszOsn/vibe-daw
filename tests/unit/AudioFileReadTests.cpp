// T-123: what plays while an audio file is not open yet (the first milliseconds of its first playback) is silence.
// Unpatched, Tracktion left the right channel of mono files unwritten and played whatever the memory held, up to
// +173 dBFS (cmake/Dependencies.cmake, tracktion_AudioFileCache.cpp).

#include "support/AudioFixtures.h"
#include "support/TestEngine.h"
#include "vibe/commands/CommandDispatcher.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <chrono>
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
    std::unique_ptr<juce::AudioFormatReader> source (flac.createReaderFor (path.createInputStream().release(), true));
    REQUIRE (source != nullptr);
    const auto buffered = std::make_shared<tracktion::BufferedAudioReader> (std::move (source), notStarted);
    const auto reader = testEngine.engine().getAudioFileManager().cache.createFallbackReader (
        [&buffered] (juce::TimeSliceThread&, int) -> std::unique_ptr<tracktion::FallbackReader>
        { return std::make_unique<tracktion::BufferedFileReaderWrapper> (buffered); });
    REQUIRE (reader != nullptr);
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
