// T-164, T-165, T-167: what the built-in filter, compressor, delay, reverb and chorus do to a signal, and the synth to
// a note, measured from renders, equals the tables in tests/fixtures, which ui/test (filterResponse, compressorCurve,
// timeEffects, synthPanel) compares with the drawings of the device panels (support/DeviceMeasurement.h).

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

TEST_CASE ("T-165 AC1 the measured repeats of the delay are those the UI's drawing is tested against",
           "[devices][effects][delay]")
{
    constexpr double rate = 48000.0;
    constexpr std::size_t clickAt = 480;
    std::vector<float> click (static_cast<std::size_t> (5.5 * rate));
    click[clickAt] = 0.5f;
    vibe::test::DeviceMeasurement measurement (click, rate);
    const auto dry = measurement.renderDry();
    const auto dryPeak = static_cast<double> (dry.at (clickAt));

    // The time after the click in ms and the level in dB of the dry sound and of the first two repeats. A time between
    // two samples spreads a repeat over its neighbours: their centre is the time, their sum the level.
    const auto measure = [&] (double bpm, const json& settings)
    {
        measurement.setTempo (bpm);
        const auto wet = measurement.renderThrough ("delay", settings);
        json values = json::array();
        for (std::size_t i = 0; i < wet.signal.size() && values.size() < 6; ++i)
        {
            if (std::abs (wet.signal[i]) < 1.0e-6f)
                continue;
            double sum = 0.0;
            double moment = 0.0;
            for (const auto end = std::min (i + 8, wet.signal.size()); i < end; ++i)
            {
                sum += static_cast<double> (wet.signal[i]);
                moment += static_cast<double> (wet.signal[i]) * (static_cast<double> (i) - clickAt);
            }
            values.push_back (vibe::test::roundedDb (moment / sum * 1000.0 / rate));
            values.push_back (vibe::test::roundedDb (20.0 * std::log10 (sum / dryPeak)));
        }
        return json{{"bpm", bpm}, {"parameters", wet.parameters}, {"timesAndLevels", values}};
    };

    json cases = json::array();
    // The note value and the tempo do not count without sync.
    for (const auto time : {1.0, 37.3, 250.0, 2000.0})
        cases.push_back (measure (90.0, {{"time", time}, {"noteValue", 3}, {"feedback", 35}, {"mix", 30}}));
    for (int note = 0; note < 18; ++note)
        cases.push_back (measure (137.0, {{"sync", 1}, {"noteValue", note}, {"feedback", 95}, {"mix", 80}}));
    for (const auto bpm : {60.0, 90.0, 120.0, 240.0})
        cases.push_back (measure (bpm, {{"sync", 1}, {"noteValue", 9}, {"feedback", 50}, {"mix", 50}}));
    vibe::test::checkMeasurementTable ("delay-repeats.json", {{"cases", cases}}, "timesAndLevels", 0.01);
}

TEST_CASE ("T-165 the measured decay of the reverb is the one the UI's drawing is tested against",
           "[devices][effects][reverb]")
{
    // The energy of the reverb of a click in a band, in windows around these times, against the first window.
    const std::vector<double> times{0.2, 0.4, 0.7, 1.0, 1.5, 2.5};
    constexpr double windowSeconds = 0.1;
    const std::vector<std::pair<std::string, std::pair<double, double>>> bands{{"low", {50.0, 450.0}},
                                                                               {"high", {4800.0, 5200.0}}};
    json cases = json::array();
    for (const auto rate : {48000.0, 96000.0})
    {
        std::vector<float> click (static_cast<std::size_t> (3.0 * rate));
        click[0] = 0.9f;
        vibe::test::DeviceMeasurement measurement (click, rate);
        for (const auto& [size, damping] :
             std::vector<std::pair<int, int>>{{50, 50}, {0, 0}, {0, 100}, {100, 0}, {100, 100}, {80, 25}})
        {
            const auto wet = measurement.renderThrough ("reverb", {{"size", size}, {"damping", damping}, {"mix", 100}});
            const auto energyAt = [&] (double time, std::pair<double, double> band)
            {
                const auto length = static_cast<std::size_t> (windowSeconds * rate);
                const auto start = static_cast<std::size_t> (std::lround ((time - windowSeconds / 2.0) * rate));
                double energy = 0.0;
                for (auto frequency = band.first; frequency <= band.second; frequency += 1.0 / windowSeconds)
                {
                    const auto step = std::polar (1.0, -juce::MathConstants<double>::twoPi * frequency / rate);
                    std::complex<double> phase = 1.0;
                    std::complex<double> sum;
                    for (std::size_t i = 0; i < length; ++i, phase *= step)
                    {
                        const auto hann = 0.5 - 0.5 * std::cos (juce::MathConstants<double>::twoPi *
                                                                static_cast<double> (i) / static_cast<double> (length));
                        sum += hann * static_cast<double> (wet.signal.at (start + i)) * phase;
                    }
                    energy += std::norm (sum);
                }
                return 10.0 * std::log10 (energy);
            };
            for (const auto& [name, band] : bands)
            {
                const auto first = energyAt (times.front(), band);
                json decay = json::array();
                for (const auto time : times)
                    // Further down one would measure the rounding of the samples.
                    decay.push_back (std::max (-70.0, vibe::test::roundedDb (energyAt (time, band) - first)));
                cases.push_back (
                    {{"sampleRate", rate}, {"parameters", wet.parameters}, {"band", name}, {"decayDb", decay}});
            }
        }
    }
    vibe::test::checkMeasurementTable ("reverb-decay.json", {{"times", times}, {"cases", cases}}, "decayDb", 0.1);
}

TEST_CASE ("T-165 the measured delay of the chorus is the wave the UI's drawing is tested against",
           "[devices][effects][chorus]")
{
    // A signal that rises steadily: how far the output lies below the input tells how old it is. The wave has begun
    // before the first sample, because a render starts the devices earlier (0.5 s).
    constexpr double rate = 48000.0;
    constexpr double seconds = 3.0;
    std::vector<float> ramp (static_cast<std::size_t> (seconds * rate));
    for (std::size_t i = 0; i < ramp.size(); ++i)
        ramp[i] = static_cast<float> (0.9 * static_cast<double> (i) / static_cast<double> (ramp.size()));
    vibe::test::DeviceMeasurement measurement (ramp, rate);
    const auto dry = measurement.renderDry();
    const auto risePerMs =
        static_cast<double> (dry.at (dry.size() - 100)) / static_cast<double> (dry.size() - 100) * rate / 1000.0;
    std::vector<double> times;
    for (int i = 1; i < 29; ++i)
        times.push_back (i / 10.0);

    json cases = json::array();
    for (const auto& [chorusRate, depth] :
         std::vector<std::pair<double, double>>{{0.8, 3.0}, {0.05, 10.0}, {5.0, 10.0}, {1.3, 0.0}, {2.7, 6.5}})
    {
        const auto wet = measurement.renderThrough ("chorus", {{"rate", chorusRate}, {"depth", depth}, {"mix", 100}});
        for (const auto right : {false, true})
        {
            json delays = json::array();
            for (const auto time : times)
            {
                const auto at = static_cast<std::size_t> (std::lround (time * rate));
                const auto out = static_cast<double> ((right ? wet.right : wet.signal).at (at));
                delays.push_back (vibe::test::roundedDb ((static_cast<double> (dry.at (at)) - out) / risePerMs));
            }
            cases.push_back ({{"parameters", wet.parameters}, {"right", right}, {"delayMs", delays}});
        }
    }
    vibe::test::checkMeasurementTable ("chorus-delay.json", {{"times", times}, {"cases", cases}}, "delayMs", 0.02);
}

namespace
{
/** The synth with an open filter and an envelope that is up from the first ms on: only the oscillators count. */
json plainSynth (const json& settings)
{
    json all{{"filterCutoff", 20000}, {"ampEnvAttack", 1}, {"ampEnvSustain", 100}, {"osc2Level", 0}};
    all.update (settings);
    return all;
}
/** Level of an oscillator at 100 % and velocity 127. */
constexpr double synthFullScale = 0.5;
} // namespace

TEST_CASE ("T-167 AC2 the measured waves of the synth are those the UI's drawing is tested against", "[devices][synth]")
{
    constexpr double rate = 48000.0;
    constexpr int pitch = 12; // so low that the filter and the rounded edges hardly count
    const auto noteHz = 440.0 * std::pow (2.0, (pitch - 69) / 12.0);
    vibe::test::DeviceMeasurement measurement (vibe::test::MeasuredNote{pitch, 1.0}, 1.0, rate);
    // In waves of the note, from its start.
    std::vector<double> waves;
    for (int i = 0; i < 60; ++i)
        waves.push_back (std::round ((0.037 + i * 0.0713) * 1.0e4) / 1.0e4);

    std::vector<json> settings;
    for (int waveform = 0; waveform < 4; ++waveform)
        settings.push_back ({{"osc1Waveform", waveform}, {"osc1Level", 100}});
    settings.push_back ({{"osc1Waveform", 1}, {"osc1Octave", 3}, {"osc1Level", 35}});
    settings.push_back ({{"osc1Waveform", 2}, {"osc1Octave", -3}, {"osc1Detune", 100}, {"osc1Level", 80}});
    settings.push_back ({{"osc1Waveform", 3},
                         {"osc1Detune", -40},
                         {"osc1Level", 100},
                         {"osc2Waveform", 2},
                         {"osc2Octave", 1},
                         {"osc2Detune", 25},
                         {"osc2Level", 70}});
    json cases = json::array();
    for (const auto& setting : settings)
    {
        const auto wet = measurement.renderThrough ("synth", plainSynth (setting));
        json values = json::array();
        for (const auto wave : waves)
            values.push_back (vibe::test::roundedDb (
                static_cast<double> (wet.signal.at (static_cast<std::size_t> (std::lround (wave / noteHz * rate)))) /
                synthFullScale));
        cases.push_back ({{"parameters", wet.parameters}, {"values", values}});
    }
    vibe::test::checkMeasurementTable ("synth-waves.json", {{"waves", waves}, {"cases", cases}}, "values", 0.005);
}

TEST_CASE ("T-167 the measured envelopes of the synth are those the UI's drawing is tested against", "[devices][synth]")
{
    constexpr double rate = 48000.0;
    constexpr double noteOff = 0.6;
    vibe::test::DeviceMeasurement measurement (vibe::test::MeasuredNote{0, noteOff}, 3.0, rate);
    // Away from the steps of the square wave of 1.02 Hz that carries the envelope: every 0.489 s.
    const std::vector<double> times{0.0005, 0.0015, 0.004, 0.01, 0.02, 0.03, 0.05, 0.08, 0.12, 0.17,
                                    0.25,   0.35,   0.45,  0.55, 0.59, 0.61, 0.65, 0.7,  0.75, 0.85,
                                    0.93,   1.05,   1.2,   1.4,  1.6,  1.8,  2.1,  2.4,  2.7,  2.9};
    json cases = json::array();
    for (const auto& [attack, decay, sustain, release] : std::vector<std::array<double, 4>>{{5, 250, 70, 150},
                                                                                            {1, 1, 50, 10000},
                                                                                            {40, 100, 40, 1000},
                                                                                            {300, 1000, 0, 500},
                                                                                            {1500, 10, 30, 1},
                                                                                            {200, 10000, 100, 2000},
                                                                                            {1, 300, 0, 100}})
    {
        const auto wet = measurement.renderThrough ("synth", plainSynth ({{"osc1Waveform", 3},
                                                                          {"osc1Octave", -3},
                                                                          {"osc1Level", 100},
                                                                          {"ampEnvAttack", attack},
                                                                          {"ampEnvDecay", decay},
                                                                          {"ampEnvSustain", sustain},
                                                                          {"ampEnvRelease", release}}));
        json levels = json::array();
        for (const auto time : times)
            levels.push_back (vibe::test::roundedDb (
                std::abs (static_cast<double> (wet.signal.at (static_cast<std::size_t> (std::lround (time * rate))))) /
                synthFullScale));
        cases.push_back ({{"parameters", wet.parameters}, {"levels", levels}});
    }
    vibe::test::checkMeasurementTable ("synth-envelope.json",
                                       {{"noteOff", noteOff}, {"times", times}, {"cases", cases}}, "levels", 0.005);
}

TEST_CASE ("T-167 the measured filter of the synth is the one the UI's curve is tested against", "[devices][synth]")
{
    // The harmonics of a saw of 55 Hz through each filter, against the same through the first one, over one second.
    constexpr double fundamental = 55.0;
    const std::vector<int> harmonics{1, 2, 4, 9, 18, 36, 73, 145, 218, 290};
    std::vector<double> frequencies;
    for (const auto harmonic : harmonics)
        frequencies.push_back (harmonic * fundamental);
    std::vector<json> settings{{{"filterCutoff", 20000}}};
    for (int type = 0; type < 3; ++type)
        for (const auto& [cutoff, resonance, amount] : std::vector<std::array<double, 3>>{
                 {1000, 0.707, 0}, {300, 10, 0}, {5000, 0.5, -2}, {400, 3, 2.5}, {9000, 2, 8}})
            settings.push_back ({{"filterType", type},
                                 {"filterCutoff", cutoff},
                                 {"filterResonance", resonance},
                                 {"filterEnvAmount", amount}});
    json cases = json::array();
    for (const auto rate : {44100.0, 96000.0})
    {
        vibe::test::DeviceMeasurement measurement (vibe::test::MeasuredNote{33, 2.0}, 2.0, rate);
        std::vector<double> reference;
        for (auto setting : settings)
        {
            // The envelope stays at its top.
            setting.update ({{"osc1Level", 100}, {"filterEnvAttack", 1}, {"filterEnvSustain", 100}});
            const auto wet = measurement.renderThrough ("synth", plainSynth (setting));
            json response = json::array();
            for (std::size_t i = 0; i < frequencies.size(); ++i)
            {
                std::complex<double> sum;
                const auto omega = juce::MathConstants<double>::twoPi * frequencies[i] / rate;
                for (auto at = static_cast<std::size_t> (rate); at < static_cast<std::size_t> (2.0 * rate); ++at)
                    sum +=
                        static_cast<double> (wet.signal.at (at)) * std::polar (1.0, -omega * static_cast<double> (at));
                const auto db = 20.0 * std::log10 (std::abs (sum));
                if (reference.size() < frequencies.size())
                    reference.push_back (db);
                // Further down one would measure the rounding of the samples: the high harmonics are quiet themselves.
                response.push_back (std::max (-50.0, vibe::test::roundedDb (db - reference[i])));
            }
            cases.push_back ({{"sampleRate", rate}, {"parameters", wet.parameters}, {"responseDb", response}});
        }
    }
    vibe::test::checkMeasurementTable ("synth-filter.json", {{"frequencies", frequencies}, {"cases", cases}},
                                       "responseDb", 0.05);
}
