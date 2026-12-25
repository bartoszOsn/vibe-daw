// T-163 AC1: the frequency response of the built-in EQ, measured from renders of 13 sine waves, equals the table in
// tests/fixtures/eq-response.json, which ui/test/eqResponse.test.ts compares with the drawn curve
// (support/DeviceMeasurement.h).

#include "support/DeviceMeasurement.h"

#include <array>

using nlohmann::json;

namespace
{
constexpr double toleranceDb = 0.05; // rounding differs between compilers; with the 0.1 dB of the UI test far below 0.5

const std::vector<double> frequencies{20, 28, 45, 80, 200, 500, 1000, 3000, 7000, 12000, 16000, 19000, 20000};

/** The settings to measure. Bands in series add up in dB, so each entry covers several, also at the limits. */
const std::vector<json>& settingsToMeasure()
{
    const auto bands = [] (const std::array<double, 12>& v)
    {
        return json{{"lowShelfFreq", v[0]}, {"lowShelfGain", v[1]},  {"lowShelfQ", v[2]},      {"mid1Freq", v[3]},
                    {"mid1Gain", v[4]},     {"mid1Q", v[5]},         {"mid2Freq", v[6]},       {"mid2Gain", v[7]},
                    {"mid2Q", v[8]},        {"highShelfFreq", v[9]}, {"highShelfGain", v[10]}, {"highShelfQ", v[11]}};
    };
    static const std::vector<json> settings{
        bands ({150, -9.5, 1.2, 420, 4.3, 0.8, 3300, -6.7, 3.1, 9000, 8.2, 0.5}),
        bands ({20, 20, 4, 1000, -12, 2, 18500, 15, 4, 4000, 3, 0.707}),
        bands ({40, -20, 0.1, 25, 20, 4, 6000, 0, 1, 20000, 20, 4}),
        bands ({100, 0, 1, 500, 10, 0.5, 20000, -20, 0.1, 12000, -20, 0.1}),
    };
    return settings;
}
} // namespace

TEST_CASE ("T-163 AC1 the measured response of the EQ is the one the UI's curve is tested against",
           "[devices][effects][eq]")
{
    json cases = json::array();
    for (const auto rate : {44100.0, 48000.0, 96000.0, 192000.0})
        for (const auto& entry : vibe::test::measureResponses ("eq", settingsToMeasure(), frequencies, rate))
        {
            REQUIRE (entry.at ("parameters").size() == 12);
            cases.push_back (entry);
        }
    vibe::test::checkMeasurementTable ("eq-response.json", {{"frequencies", frequencies}, {"cases", cases}},
                                       "responseDb", toleranceDb);
}
