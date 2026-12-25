#pragma once

// Measures what a built-in device does to a signal, by rendering the engine with and without it, and keeps the result
// as a table in tests/fixtures (T-163 to T-167). The UI draws device curves with formulas of its own, and its unit
// tests compare them with the same tables: so a change of the engine's sound fails in C++, and one of the drawn curve
// there. VIBE_UPDATE_GOLDENS=1 writes the tables again.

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
#include <string_view>
#include <utility>
#include <vector>

namespace vibe::test
{
/** A note for an instrument, from the start of the project. */
struct MeasuredNote
{
    int pitch = 60;
    double seconds = 1.0;
};

/** A project with one track, which plays a mono signal for an effect, or a note at velocity 127 for an instrument. */
class DeviceMeasurement final
{
public:
    DeviceMeasurement (const std::vector<float>& signal, double sampleRate)
        : rate (sampleRate)
        , seconds (static_cast<double> (signal.size()) / sampleRate)
    {
        call ("project.new");
        track = call ("track.create", {{"kind", "audio"}}).at ("track").at ("id");
        juce::AudioBuffer<float> buffer (1, static_cast<int> (signal.size()));
        std::copy (signal.begin(), signal.end(), buffer.getWritePointer (0));
        const auto file = testEngine.tempDir().file ("signal.wav");
        REQUIRE (writeWav (file, buffer, rate, 32));
        call ("clip.importAudio",
              {{"trackId", track}, {"filePath", file.getFullPathName().toStdString()}, {"start", 0}});
    }

    /** Renders `lengthSeconds`. */
    DeviceMeasurement (const MeasuredNote& note, double lengthSeconds, double sampleRate)
        : rate (sampleRate)
        , seconds (lengthSeconds)
        , addDevice ("device.addInstrument")
    {
        call ("project.new");
        setTempo (60.0); // a beat is a second
        track = call ("track.create", {{"kind", "midi"}}).at ("track").at ("id");
        const auto clip =
            call ("clip.createMidi", {{"trackId", track}, {"start", 0}, {"length", std::ceil (lengthSeconds)}});
        const nlohmann::json added{{"pitch", note.pitch}, {"start", 0}, {"length", note.seconds}, {"velocity", 127}};
        call ("notes.add", {{"clipId", clip.at ("clip").at ("id")}, {"notes", nlohmann::json::array ({added})}});
    }

    /** Left channel of the master without a device. */
    [[nodiscard]] std::vector<float> renderDry() { return render().front(); }

    void setTempo (double bpm) { call ("transport.setTempo", {{"tempoBpm", bpm}}); }

    struct Wet
    {
        nlohmann::json parameters; ///< the values of all parameters, by id
        std::vector<float> signal; ///< left channel
        std::vector<float> right;
    };

    /** The same through a new device with `settings` (parameter id to value; the others keep their defaults). */
    [[nodiscard]] Wet renderThrough (const std::string& pluginId, const nlohmann::json& settings)
    {
        const auto device = call (addDevice, {{"trackId", track}, {"pluginId", pluginId}}).at ("device").at ("id");
        Wet wet;
        const auto listed = call ("device.listParameters", {{"deviceId", device}});
        for (const auto& parameter : listed.at ("parameters"))
            wet.parameters[parameter.at ("id").get<std::string>()] = parameter.at ("value");
        for (const auto& [id, value] : settings.items())
        {
            call ("device.setParameter", {{"deviceId", device}, {"parameterId", id}, {"value", value}});
            wet.parameters[id] = value;
        }
        auto channels = render();
        wet.signal = std::move (channels.front());
        wet.right = std::move (channels.back());
        call ("device.remove", {{"deviceId", device}});
        return wet;
    }

private:
    nlohmann::json call (std::string_view method, const nlohmann::json& params = nlohmann::json::object())
    {
        const auto result = dispatcher.dispatch (method, params);
        INFO (std::string (method) << " " << params.dump() << " -> " << result.toJson().dump());
        REQUIRE (result.ok());
        return result.value();
    }

    /** Both channels of the master. */
    std::array<std::vector<float>, 2> render()
    {
        RenderOptions options;
        options.sampleRate = rate;
        const auto file = testEngine.tempDir().file ("render.wav");
        const auto result =
            renderToWav (*dispatcher.context().project(),
                         {tracktion::TimePosition(), tracktion::TimePosition::fromSeconds (seconds)}, file, options);
        INFO (result.error);
        REQUIRE (result.ok);
        juce::AudioFormatManager formats;
        formats.registerBasicFormats();
        const std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (file));
        REQUIRE (reader != nullptr);
        juce::AudioBuffer<float> buffer (2, static_cast<int> (reader->lengthInSamples));
        REQUIRE (reader->read (&buffer, 0, buffer.getNumSamples(), 0, true, true));
        const auto channel = [&buffer] (int index)
        {
            const auto* const data = buffer.getReadPointer (index);
            return std::vector<float> (data, data + buffer.getNumSamples());
        };
        return {channel (0), channel (1)};
    }

    TestEngine testEngine;
    commands::CommandDispatcher dispatcher{testEngine.engine()};
    double rate;
    double seconds;
    std::string addDevice = "device.addEffect";
    std::string track;
};

/** To 0.001 (dB, ms), as the tables keep it. */
inline double roundedDb (double db)
{
    return std::round (db * 1000.0) / 1000.0 + 0.0; // + 0.0: no "-0.0"
}

/**
    The lowest gain in the tables. Further down one would measure the rounding of the audio's single-precision samples,
    which differs between compilers.
*/
constexpr double responseFloorDb = -100.0;

/**
    The frequency response of a device for each of `settings` at `rate`, in dB at `frequencies` (whole Hz).
    Measured with steady sine waves, not an impulse: some of the engine's filters run in single precision, and at low
    frequencies the little energy of an impulse drowns in their rounding (errors of several dB at 192 kHz that no real
    sound has).
*/
inline nlohmann::json measureResponses (const std::string& pluginId, const std::vector<nlohmann::json>& settings,
                                        const std::vector<double>& frequencies, double rate)
{
    constexpr int settleSeconds = 2;   // the longest ringing (20 Hz) is gone long before
    constexpr int measuredSeconds = 1; // whole periods of every frequency, so they do not disturb each other
    std::vector<float> tones (static_cast<std::size_t> ((settleSeconds + measuredSeconds) * rate));
    for (std::size_t i = 0; i < tones.size(); ++i)
    {
        double sum = 0.0;
        for (const auto frequency : frequencies)
            sum += std::sin (juce::MathConstants<double>::twoPi * frequency * static_cast<double> (i) / rate);
        tones[i] = static_cast<float> (0.05 * sum);
    }
    const auto levelAt = [rate] (const std::vector<float>& signal, double frequency)
    {
        std::complex<double> sum;
        const auto omega = juce::MathConstants<double>::twoPi * frequency / rate;
        for (auto i = static_cast<std::size_t> (settleSeconds * rate); i < signal.size(); ++i)
            sum += static_cast<double> (signal[i]) * std::polar (1.0, -omega * static_cast<double> (i));
        return 20.0 * std::log10 (std::abs (sum));
    };

    DeviceMeasurement measurement (tones, rate);
    const auto dry = measurement.renderDry();
    nlohmann::json cases = nlohmann::json::array();
    for (const auto& setting : settings)
    {
        const auto wet = measurement.renderThrough (pluginId, setting);
        nlohmann::json response = nlohmann::json::array();
        for (const auto frequency : frequencies)
            response.push_back (
                std::max (responseFloorDb, roundedDb (levelAt (wet.signal, frequency) - levelAt (dry, frequency))));
        cases.push_back ({{"sampleRate", rate}, {"parameters", wet.parameters}, {"responseDb", response}});
    }
    return cases;
}

/**
    Compares `measured` with tests/fixtures/<name>, or writes that file. Both have the array `cases`, whose entries hold
    one array of numbers (dB, ms) under `valuesKey`; everything else must be equal.
*/
inline void checkMeasurementTable (const juce::String& name, const nlohmann::json& measured,
                                   const std::string& valuesKey, double tolerance)
{
    using nlohmann::json;
    const juce::File file (juce::String::fromUTF8 (VIBE_GOLDENS_DIR) + "/../fixtures/" + name);
    const auto* const update = std::getenv ("VIBE_UPDATE_GOLDENS");
    if (update != nullptr && std::string (update) == "1")
        REQUIRE (file.replaceWithText (juce::String::fromUTF8 (measured.dump (1).c_str()) + "\n"));

    const auto table = json::parse (file.loadFileAsString().toStdString());
    const auto withoutValues = [&valuesKey] (json whole)
    {
        for (auto& entry : whole.at ("cases"))
            entry.erase (valuesKey);
        return whole;
    };
    REQUIRE (withoutValues (table) == withoutValues (measured));
    for (std::size_t i = 0; i < measured.at ("cases").size(); ++i)
    {
        const auto expected = table.at ("cases").at (i).at (valuesKey).get<std::vector<double>>();
        const auto actual = measured.at ("cases").at (i).at (valuesKey).get<std::vector<double>>();
        INFO (measured.at ("cases").at (i).dump());
        REQUIRE (expected.size() == actual.size());
        double worst = 0.0;
        for (std::size_t j = 0; j < actual.size(); ++j)
            worst = std::max (worst, std::abs (expected[j] - actual[j]));
        CHECK (worst < tolerance);
    }
}
} // namespace vibe::test
