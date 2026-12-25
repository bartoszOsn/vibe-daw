// T-164 AC2: what the built-in filter and compressor do to a signal, measured from renders, equals the tables in
// tests/fixtures, which ui/test/filterResponse.test.ts and ui/test/compressorCurve.test.ts compare with the curves of
// the device panels (support/DeviceMeasurement.h).

#include "support/DeviceMeasurement.h"

#include <array>
#include <utility>

using nlohmann::json;

TEST_CASE ("T-164 AC2 the measured response of the filter is the one the UI's curve is tested against",
           "[devices][effects][filter]")
{
    const std::vector<double> frequencies{20,   30,   50,   100,   200,   500,   900,  1000,
                                          1100, 2000, 5000, 10000, 15000, 18000, 19500};
    // Both modes, with the cutoff and the resonance at and between their limits.
    std::vector<json> settings;
    for (const auto mode : {0, 1})
        for (const auto& [cutoff, resonance] :
             std::vector<std::pair<double, double>>{{1000, 0.707}, {20, 10}, {20000, 0.5}, {15000, 10}})
            settings.push_back ({{"mode", mode}, {"cutoff", cutoff}, {"resonance", resonance}});

    json cases = json::array();
    // At 40 kHz the engine limits the cutoff to 49 % of the rate: 19600 Hz.
    for (const auto rate : {40000.0, 44100.0, 48000.0, 192000.0})
        for (const auto& entry : vibe::test::measureResponses ("filter", settings, frequencies, rate))
            cases.push_back (entry);
    vibe::test::checkMeasurementTable ("filter-response.json", {{"frequencies", frequencies}, {"cases", cases}},
                                       "responseDb", 0.05);
}

TEST_CASE ("T-164 the measured curve of the compressor is the one the UI's curve is tested against",
           "[devices][effects][compressor]")
{
    constexpr double rate = 48000.0;
    constexpr double stepSeconds = 0.5; // far longer than the attack below: the gain has settled at the end of a step
    // Constant levels in dBFS, rising, also close to the thresholds below, where a soft knee would show.
    const std::vector<double> inputDb{-60, -50, -41, -40, -39, -30, -21, -20, -19, -12, -6, 0, 6};
    const auto stepLength = static_cast<std::size_t> (stepSeconds * rate);
    std::vector<float> steps;
    for (const auto level : inputDb)
        steps.insert (steps.end(), stepLength, static_cast<float> (std::pow (10.0, level / 20.0)));
    vibe::test::DeviceMeasurement measurement (steps, rate);
    const auto dry = measurement.renderDry();

    json cases = json::array();
    for (const auto& [threshold, ratio, makeup] : std::vector<std::array<double, 3>>{
             {-20, 4, 0}, {-40, 2, 6}, {-60, 20, 24}, {-20, 1, 3}, {0, 20, 0}, {-12.5, 1.5, 24}})
    {
        const auto wet = measurement.renderThrough (
            "compressor",
            {{"threshold", threshold}, {"ratio", ratio}, {"attack", 1}, {"release", 100}, {"makeup", makeup}});
        json output = json::array();
        for (std::size_t i = 0; i < inputDb.size(); ++i)
        {
            // The gain times the nominal level: the level of the track itself does not count.
            const auto at = (i + 1) * stepLength - stepLength / 10;
            const auto gain = static_cast<double> (wet.signal.at (at)) / static_cast<double> (dry.at (at));
            output.push_back (vibe::test::roundedDb (inputDb[i] + 20.0 * std::log10 (gain)));
        }
        cases.push_back ({{"parameters", wet.parameters}, {"outputDb", output}});
    }
    vibe::test::checkMeasurementTable ("compressor-curve.json", {{"inputDb", inputDb}, {"cases", cases}}, "outputDb",
                                       0.05);
}
