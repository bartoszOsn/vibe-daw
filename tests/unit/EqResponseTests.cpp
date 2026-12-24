// T-163 AC1: the frequency response of the built-in EQ, measured from renders of 13 sine waves, equals the table in
// tests/fixtures/eq-response.json. The UI draws its curve with formulas of its own, and ui/test/eqResponse.test.ts
// compares them with the same table: so a change of the engine's filters fails here, and one of the drawn curve there.
// VIBE_UPDATE_GOLDENS=1 writes the table again.
// Steady sine waves, not an impulse: the engine's filters run in single precision, and at low frequencies the little
// energy of an impulse drowns in their rounding (errors of several dB at 192 kHz that no real sound has).

#include "support/GoldenCompare.h"
#include "support/TestEngine.h"
#include "vibe/analysis/OfflineRender.h"
#include "vibe/commands/CommandDispatcher.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstdlib>
#include <memory>
#include <string>
#include <vector>

using nlohmann::json;
using vibe::commands::CommandDispatcher;

namespace
{
constexpr int settleSeconds = 2;     // the longest ringing (20 Hz) is gone long before
constexpr int measuredSeconds = 1;   // whole periods of every frequency, so they do not disturb each other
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

struct Fixture
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher{testEngine.engine()};

    json call (std::string_view method, const json& params = json::object())
    {
        const auto result = dispatcher.dispatch (method, params);
        INFO (std::string (method) << " " << params.dump() << " -> " << result.toJson().dump());
        REQUIRE (result.ok());
        return result.value();
    }

    /** Left channel of the rendered master. */
    std::vector<float> render (double rate)
    {
        vibe::RenderOptions options;
        options.sampleRate = rate;
        const auto file = testEngine.tempDir().file ("render.wav");
        const auto result = vibe::renderToWav (
            *dispatcher.context().project(),
            {tracktion::TimePosition(), tracktion::TimePosition::fromSeconds (settleSeconds + measuredSeconds)}, file,
            options);
        INFO (result.error);
        REQUIRE (result.ok);
        juce::AudioFormatManager formats;
        formats.registerBasicFormats();
        const std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (file));
        REQUIRE (reader != nullptr);
        juce::AudioBuffer<float> buffer (2, static_cast<int> (reader->lengthInSamples));
        REQUIRE (reader->read (&buffer, 0, buffer.getNumSamples(), 0, true, true));
        const auto* const left = buffer.getReadPointer (0);
        return {left, left + buffer.getNumSamples()};
    }
};

double levelAt (const std::vector<float>& signal, double frequency, double rate)
{
    std::complex<double> sum;
    const auto omega = juce::MathConstants<double>::twoPi * frequency / rate;
    for (auto i = static_cast<std::size_t> (settleSeconds * rate); i < signal.size(); ++i)
        sum += static_cast<double> (signal[i]) * std::polar (1.0, -omega * static_cast<double> (i));
    return 20.0 * std::log10 (std::abs (sum));
}

/** The responses of all settings at `rate`, as in the table. */
json measure (double rate)
{
    Fixture f;
    f.call ("project.new");
    const auto track = f.call ("track.create", {{"kind", "audio"}}).at ("track").at ("id");
    juce::AudioBuffer<float> tones (1, static_cast<int> ((settleSeconds + measuredSeconds) * rate));
    for (int i = 0; i < tones.getNumSamples(); ++i)
    {
        double sum = 0.0;
        for (const auto frequency : frequencies)
            sum += std::sin (juce::MathConstants<double>::twoPi * frequency * i / rate);
        tones.setSample (0, i, static_cast<float> (0.05 * sum));
    }
    const auto file = f.testEngine.tempDir().file ("tones.wav");
    REQUIRE (vibe::test::writeWav (file, tones, rate, 24));
    f.call ("clip.importAudio", {{"trackId", track}, {"filePath", file.getFullPathName().toStdString()}, {"start", 0}});
    const auto dry = f.render (rate);

    json cases = json::array();
    for (const auto& settings : settingsToMeasure())
    {
        const auto device =
            f.call ("device.addEffect", {{"trackId", track}, {"pluginId", "eq"}}).at ("device").at ("id");
        const auto listed = f.call ("device.listParameters", {{"deviceId", device}});
        json bands;
        for (const auto& parameter : listed.at ("parameters"))
            bands[parameter.at ("id").get<std::string>()] = parameter.at ("value");
        for (const auto& [id, value] : settings.items())
        {
            f.call ("device.setParameter", {{"deviceId", device}, {"parameterId", id}, {"value", value}});
            bands[id] = value;
        }
        const auto wet = f.render (rate);
        json response = json::array();
        for (const auto frequency : frequencies)
        {
            const auto db = levelAt (wet, frequency, rate) - levelAt (dry, frequency, rate);
            response.push_back (std::round (db * 1000.0) / 1000.0);
        }
        REQUIRE (bands.size() == 12);
        cases.push_back ({{"sampleRate", rate}, {"parameters", bands}, {"responseDb", response}});
        f.call ("device.remove", {{"deviceId", device}});
    }
    return cases;
}
} // namespace

TEST_CASE ("T-163 AC1 the measured response of the EQ is the one the UI's curve is tested against",
           "[devices][effects][eq]")
{
    json cases = json::array();
    for (const auto rate : {44100.0, 48000.0, 96000.0, 192000.0})
        for (const auto& entry : measure (rate))
            cases.push_back (entry);

    const juce::File file (juce::String::fromUTF8 (VIBE_GOLDENS_DIR) + "/../fixtures/eq-response.json");
    const auto* const update = std::getenv ("VIBE_UPDATE_GOLDENS");
    if (update != nullptr && std::string (update) == "1")
    {
        const json table{{"frequencies", frequencies}, {"cases", cases}};
        REQUIRE (file.replaceWithText (juce::String::fromUTF8 (table.dump (1).c_str()) + "\n"));
    }

    const auto table = json::parse (file.loadFileAsString().toStdString());
    REQUIRE (table.at ("frequencies").get<std::vector<double>>() == frequencies);
    const auto& expected = table.at ("cases");
    REQUIRE (expected.size() == cases.size());
    for (std::size_t i = 0; i < cases.size(); ++i)
    {
        INFO (cases[i].dump());
        REQUIRE (expected[i].at ("sampleRate") == cases[i].at ("sampleRate"));
        REQUIRE (expected[i].at ("parameters") == cases[i].at ("parameters"));
        double worst = 0.0;
        for (std::size_t j = 0; j < frequencies.size(); ++j)
            worst = std::max (worst, std::abs (expected[i].at ("responseDb").at (j).get<double>() -
                                               cases[i].at ("responseDb").at (j).get<double>()));
        CHECK (worst < toleranceDb);
    }
}
