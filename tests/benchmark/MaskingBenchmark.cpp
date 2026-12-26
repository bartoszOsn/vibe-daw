// T-150 AC3: analysis.masking compares a 3-minute project of 16 tracks in under 60 s. Built and run like
// PlaybackBenchmark.cpp: a debug build takes several times as long, nearly all of it in the render itself, and on
// Windows more than 60 s. The normal suite compares the same 16 tracks over a shorter time (unit/MaskingTests.cpp).

#include "support/TestEngine.h"
#include "vibe/commands/CommandDispatcher.h"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <iostream>
#include <string>
#include <string_view>

using nlohmann::json;

TEST_CASE ("T-150 AC3 16 tracks of 3 minutes are compared in under 60 s", "[benchmark]")
{
    vibe::test::TestEngine testEngine;
    vibe::commands::CommandDispatcher dispatcher{testEngine.engine()};
    const auto call = [&] (std::string_view method, const json& params = json::object())
    {
        const auto result = dispatcher.dispatch (method, params);
        INFO (std::string (method) << " -> " << result.toJson().dump());
        REQUIRE (result.ok());
        return result.value();
    };

    constexpr double songBeats = 360.0; // 180 s at 120 BPM
    call ("project.new");
    for (int i = 0; i < 16; ++i)
    {
        const std::string track = call ("track.create", {{"kind", "midi"}, {"name", "Part " + std::to_string (i + 1)}})
                                      .at ("track")
                                      .at ("id");
        call ("device.addInstrument", {{"trackId", track}});
        call ("device.addEffect", {{"trackId", track}, {"pluginId", "eq"}});
        call ("device.addEffect", {{"trackId", track}, {"pluginId", "compressor"}});
        const auto clip =
            call ("clip.createMidi", {{"trackId", track}, {"start", 0}, {"length", songBeats}}).at ("clip").at ("id");
        json notes = json::array();
        for (double beat = 0.0; beat < songBeats; beat += 1.0)
            for (const auto interval : {0, 7})
                notes.push_back (
                    {{"pitch", 36 + 3 * i + interval}, {"start", beat}, {"length", 0.75}, {"velocity", 100}});
        call ("notes.add", {{"clipId", clip}, {"notes", notes}});
    }

    const auto begin = std::chrono::steady_clock::now();
    const auto result = call ("analysis.masking");
    const auto took = std::chrono::duration<double> (std::chrono::steady_clock::now() - begin).count();
    std::cout << "T-150 BENCHMARK masking, 16 tracks, 180 s: " << took << " s (limit 60 s)\n";
    CHECK (result.at ("comparedTrackIds").size() == 16);
    CHECK (result.at ("end").get<double>() > songBeats - 0.001);
    CHECK (took < 60.0);
}
