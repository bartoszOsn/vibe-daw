// T-126: parameter types (continuous, choice, toggle, frequency), choices, default plain values and
// device.setParameter `text`.
// AC1: every built-in parameter reports the right type, choices and default (table).
// AC2: choice, on/off and Hz parameters of a VST3 plugin (VibeTestTypes) are recognised, unclear ones stay continuous.
// AC3: text values with dB, Hz, kHz, ms, s, % and choices; bad text fails with invalid_params.

#include "support/TestEngine.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/ParameterText.h"

#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

using nlohmann::json;
using vibe::commands::CommandDispatcher;
using vibe::commands::ErrorCode;
using vibe::schema::ParameterType;
using vibe::test::pumpMessageLoop;

namespace
{
json call (CommandDispatcher& dispatcher, std::string_view method, const json& params = json::object())
{
    const auto result = dispatcher.dispatch (method, params);
    INFO (std::string (method) << " " << params.dump() << " -> " << result.toJson().dump());
    REQUIRE (result.ok());
    pumpMessageLoop (5);
    return result.value();
}

/** Project with a MIDI track. */
struct Fixture
{
    vibe::test::TestEngine testEngine;
    CommandDispatcher dispatcher{testEngine.engine()};
    std::string track;

    Fixture()
    {
        call (dispatcher, "project.new");
        track = call (dispatcher, "track.create", {{"kind", "midi"}}).at ("track").at ("id").get<std::string>();
    }

    std::string add (const std::string& pluginId, bool instrument = false)
    {
        return call (dispatcher, instrument ? "device.addInstrument" : "device.addEffect",
                     {{"trackId", track}, {"pluginId", pluginId}})
            .at ("device")
            .at ("id")
            .get<std::string>();
    }

    std::string addVibeTestTypes()
    {
        dispatcher.context().pluginScanner().workerExecutable = juce::File (juce::String::fromUTF8 (VIBE_ENGINE_EXE));
        const auto scanned = call (dispatcher, "plugins.scan",
                                   {{"paths", {juce::String::fromUTF8 (VIBE_TEST_TYPES_PLUGINS_DIR).toStdString()}}});
        REQUIRE (scanned.at ("failed") == json::array());
        const auto plugins = call (dispatcher, "plugins.list").at ("plugins");
        for (const auto& plugin : plugins)
            if (plugin.at ("name") == "VibeTestTypes")
                return add (plugin.at ("id").get<std::string>());
        FAIL ("VibeTestTypes is not in plugins.list");
        return {};
    }

    json parameters (const std::string& device)
    {
        return call (dispatcher, "device.listParameters", {{"deviceId", device}}).at ("parameters");
    }

    json named (const std::string& device, const std::string& name)
    {
        const auto all = parameters (device);
        for (const auto& parameter : all)
            if (parameter.at ("name") == name)
                return parameter;
        FAIL ("no parameter " << name);
        return {};
    }

    json setText (const std::string& device, const std::string& parameter, const std::string& text)
    {
        return call (dispatcher, "device.setParameter",
                     {{"deviceId", device}, {"parameterId", parameter}, {"text", text}})
            .at ("parameter");
    }

    /** The call fails with invalid_params at `path` and changes nothing; returns the message. */
    std::string refused (json params, const std::string& path = "params.text")
    {
        const json query{{"deviceId", params.at ("deviceId")}, {"parameterId", params.at ("parameterId")}};
        const auto before = call (dispatcher, "device.getParameter", query);
        const auto history = call (dispatcher, "edit.getHistory");
        const auto result = dispatcher.dispatch ("device.setParameter", params);
        INFO (params.dump() << " -> " << result.toJson().dump());
        REQUIRE_FALSE (result.ok());
        CHECK (result.error().code == ErrorCode::invalidParams);
        CHECK (result.error().data.at ("path") == path);
        CHECK (call (dispatcher, "device.getParameter", query) == before);
        CHECK (call (dispatcher, "edit.getHistory") == history);
        return result.error().message;
    }

    std::string refusedText (const std::string& device, const std::string& parameter, const std::string& text)
    {
        return refused ({{"deviceId", device}, {"parameterId", parameter}, {"text", text}});
    }
};

bool near (double a, double b, double tolerance = 1e-6)
{
    return std::abs (a - b) <= tolerance;
}

/** A hosted parameter with scripted texts. */
class FakeParameter final : public juce::AudioProcessorParameter
{
public:
    std::function<juce::String (float)> text;
    std::function<float (const juce::String&)> parse;
    juce::String label;
    int steps = 0; ///< 0: continuous

    static FakeParameter withSteps (const juce::StringArray& texts)
    {
        FakeParameter p;
        p.steps = texts.size();
        p.text = [texts] (float v) { return texts[juce::roundToInt (v * static_cast<float> (texts.size() - 1))]; };
        return p;
    }

    FakeParameter() = default;
    FakeParameter (FakeParameter&& other) noexcept
        : text (std::move (other.text))
        , parse (std::move (other.parse))
        , label (other.label)
        , steps (other.steps)
    {
    }

    float getValue() const override { return 0.5f; }
    void setValue (float) override {}
    float getDefaultValue() const override { return 0.0f; }
    juce::String getName (int) const override { return "Fake"; }
    juce::String getLabel() const override { return label; }
    juce::String getText (float normalized, int) const override { return text (normalized); }
    float getValueForText (const juce::String& t) const override { return parse ? parse (t) : 0.0f; }
    bool isDiscrete() const override { return steps > 0; }
    int getNumSteps() const override { return steps > 0 ? steps : AudioProcessorParameter::getNumSteps(); }
};
} // namespace

TEST_CASE ("T-126 AC1 every built-in parameter reports its type, choices and default",
           "[commands][devices][parameters][types]")
{
    struct Expected
    {
        std::string type;
        double defaultValue;
        std::vector<std::string> choices{};
    };
    const std::map<std::string, std::map<std::string, Expected>> table{
        {"synth",
         {{"level", {"continuous", 0}},
          {"osc1Waveform", {"choice", 2, {"Sine", "Triangle", "Saw", "Square"}}},
          {"osc1Octave", {"continuous", 0}},
          {"osc1Detune", {"continuous", 0}},
          {"osc1Level", {"continuous", 60}},
          {"osc2Waveform", {"choice", 0, {"Sine", "Triangle", "Saw", "Square"}}},
          {"osc2Octave", {"continuous", 0}},
          {"osc2Detune", {"continuous", 0}},
          {"osc2Level", {"continuous", 40}},
          {"noiseLevel", {"continuous", 0}},
          {"filterType", {"choice", 0, {"Low-pass", "High-pass", "Band-pass"}}},
          {"filterCutoff", {"frequency", 3000}},
          {"filterResonance", {"continuous", 0.707}},
          {"filterEnvAmount", {"continuous", 0}},
          {"ampEnvAttack", {"continuous", 5}},
          {"ampEnvDecay", {"continuous", 250}},
          {"ampEnvSustain", {"continuous", 70}},
          {"ampEnvRelease", {"continuous", 150}},
          {"filterEnvAttack", {"continuous", 5}},
          {"filterEnvDecay", {"continuous", 250}},
          {"filterEnvSustain", {"continuous", 30}},
          {"filterEnvRelease", {"continuous", 150}}}},
        {"sampler", {}},
        {"drumSynth", {{"kickTune", {"frequency", 50}},          {"kickSweep", {"continuous", 24}},
                       {"kickPitchDecay", {"continuous", 120}},  {"kickDecay", {"continuous", 550}},
                       {"kickAttack", {"continuous", 35}},       {"kickDrive", {"continuous", 40}},
                       {"kickVolume", {"continuous", 0}},        {"kickPan", {"continuous", 0}},
                       {"snareTune", {"frequency", 185}},        {"snareToneDecay", {"continuous", 180}},
                       {"snareNoise", {"continuous", 60}},       {"snareDecay", {"continuous", 280}},
                       {"snareBrightness", {"frequency", 9000}}, {"snareVolume", {"continuous", 0}},
                       {"snarePan", {"continuous", 0}},          {"clapTone", {"frequency", 1300}},
                       {"clapSpread", {"continuous", 10}},       {"clapDecay", {"continuous", 280}},
                       {"clapVolume", {"continuous", 0}},        {"clapPan", {"continuous", 0}},
                       {"closedHatTune", {"continuous", 0}},     {"closedHatDecay", {"continuous", 80}},
                       {"closedHatTone", {"frequency", 7500}},   {"closedHatMetal", {"continuous", 60}},
                       {"closedHatVolume", {"continuous", 0}},   {"closedHatPan", {"continuous", 0}},
                       {"openHatTune", {"continuous", 0}},       {"openHatDecay", {"continuous", 600}},
                       {"openHatTone", {"frequency", 7000}},     {"openHatMetal", {"continuous", 60}},
                       {"openHatVolume", {"continuous", 0}},     {"openHatPan", {"continuous", 0}},
                       {"lowTomTune", {"frequency", 90}},        {"lowTomSweep", {"continuous", 6}},
                       {"lowTomDecay", {"continuous", 600}},     {"lowTomAttack", {"continuous", 30}},
                       {"lowTomVolume", {"continuous", 0}},      {"lowTomPan", {"continuous", 0}},
                       {"highTomTune", {"frequency", 165}},      {"highTomSweep", {"continuous", 6}},
                       {"highTomDecay", {"continuous", 450}},    {"highTomAttack", {"continuous", 30}},
                       {"highTomVolume", {"continuous", 0}},     {"highTomPan", {"continuous", 0}},
                       {"cymbalTune", {"continuous", 0}},        {"cymbalDecay", {"continuous", 2500}},
                       {"cymbalTone", {"frequency", 3500}},      {"cymbalMetal", {"continuous", 50}},
                       {"cymbalVolume", {"continuous", 0}},      {"cymbalPan", {"continuous", 0}}}},
        {"eq",
         {{"lowShelfFreq", {"frequency", 80}},
          {"lowShelfGain", {"continuous", 0}},
          {"lowShelfQ", {"continuous", 0.70710678}},
          {"mid1Freq", {"frequency", 3000}},
          {"mid1Gain", {"continuous", 0}},
          {"mid1Q", {"continuous", 0.5}},
          {"mid2Freq", {"frequency", 5000}},
          {"mid2Gain", {"continuous", 0}},
          {"mid2Q", {"continuous", 0.5}},
          {"highShelfFreq", {"frequency", 17000}},
          {"highShelfGain", {"continuous", 0}},
          {"highShelfQ", {"continuous", 0.70710678}}}},
        {"compressor",
         {{"threshold", {"continuous", -20}},
          {"ratio", {"continuous", 4}},
          {"attack", {"continuous", 10}},
          {"release", {"continuous", 100}},
          {"makeup", {"continuous", 0}}}},
        {"reverb",
         {{"size", {"continuous", 50}},
          {"damping", {"continuous", 50}},
          {"width", {"continuous", 100}},
          {"mix", {"continuous", 25}}}},
        {"delay",
         {{"time", {"continuous", 250}},
          {"sync", {"toggle", 0, {"Off", "On"}}},
          {"noteValue",
           {"choice",
            9,
            {"1/1", "1/1 dotted", "1/1 triplet", "1/2", "1/2 dotted", "1/2 triplet", "1/4", "1/4 dotted", "1/4 triplet",
             "1/8", "1/8 dotted", "1/8 triplet", "1/16", "1/16 dotted", "1/16 triplet", "1/32", "1/32 dotted",
             "1/32 triplet"}}},
          {"feedback", {"continuous", 35}},
          {"mix", {"continuous", 30}}}},
        // The rate is a modulation rate (0.05..5 Hz), not a pitch.
        {"chorus", {{"rate", {"continuous", 0.8}}, {"depth", {"continuous", 3}}, {"mix", {"continuous", 50}}}},
        {"filter",
         {{"mode", {"choice", 0, {"Low-pass", "High-pass"}}},
          {"cutoff", {"frequency", 1000}},
          {"resonance", {"continuous", 0.707}}}},
    };

    Fixture f;
    std::set<std::string> seen;
    const auto plugins = call (f.dispatcher, "plugins.list").at ("plugins");
    for (const auto& plugin : plugins)
    {
        const auto id = plugin.at ("id").get<std::string>();
        INFO ("device " << id);
        REQUIRE (table.count (id) == 1); // a new built-in device needs a row here
        seen.insert (id);
        const auto device = f.add (id, plugin.at ("category") == "instrument");
        const auto parameters = f.parameters (device);
        const auto& expected = table.at (id);
        CHECK (parameters.size() == expected.size());
        for (const auto& parameter : parameters)
        {
            INFO (parameter.dump());
            const auto row = expected.find (parameter.at ("id").get<std::string>());
            REQUIRE (row != expected.end());
            CHECK (parameter.at ("type") == row->second.type);
            CHECK (near (parameter.at ("defaultValue").get<double>(), row->second.defaultValue));
            CHECK (parameter.at ("defaultValue") == parameter.at ("value")); // a new device is at its defaults
            CHECK (parameter.contains ("choices") == !row->second.choices.empty());
            if (!row->second.choices.empty())
            {
                CHECK (parameter.at ("choices") == json (row->second.choices));
                CHECK (parameter.at ("steps") == row->second.choices.size());
            }
        }
    }
    CHECK (seen.size() == table.size());
}

TEST_CASE ("T-126 AC2 the VST3 test plugin's choice, on/off and Hz parameters are recognised, unclear ones not",
           "[commands][devices][parameters][types][vst3]")
{
    Fixture f;
    const auto device = f.addVibeTestTypes();

    const auto mode = f.named (device, "Mode");
    INFO (mode.dump());
    CHECK (mode.at ("type") == "choice");
    CHECK (mode.at ("choices") == json ({"Low-pass", "High-pass", "Band-pass"}));
    CHECK (mode.at ("text") == "High-pass");

    const auto drive = f.named (device, "Drive");
    INFO (drive.dump());
    CHECK (drive.at ("type") == "toggle");
    CHECK (drive.at ("choices") == json ({"Off", "On"}));

    const auto cutoff = f.named (device, "Cutoff");
    INFO (cutoff.dump());
    CHECK (cutoff.at ("type") == "frequency");
    CHECK_FALSE (cutoff.contains ("choices"));
    CHECK_FALSE (cutoff.contains ("value")); // shown in Hz and kHz (ADR-066) ...
    CHECK_FALSE (cutoff.contains ("defaultValue"));

    const auto time = f.named (device, "Time");
    INFO (time.dump());
    CHECK (time.at ("type") == "continuous");
    CHECK (time.at ("defaultValue") == 500.0);

    for (const auto* name : {"Rate", "Slot", "Tone"})
    {
        const auto parameter = f.named (device, name);
        INFO (parameter.dump());
        CHECK (parameter.at ("type") == "continuous");
        CHECK_FALSE (parameter.contains ("choices"));
    }
    CHECK (f.named (device, "Slot").at ("steps") == 3); // still discrete
}

TEST_CASE ("T-126 AC2 hosted parameter types from step texts and units", "[parameters][types]")
{
    using vibe::model::detail::hostedParameterType;
    const auto typeOf = [] (const juce::StringArray& texts)
    { return hostedParameterType (FakeParameter::withSteps (texts)).type; };

    CHECK (typeOf ({"Off", "On"}) == ParameterType::toggle);
    CHECK (typeOf ({"no", "yes"}) == ParameterType::toggle);
    CHECK (typeOf ({"0", "1"}) == ParameterType::toggle);
    CHECK (typeOf ({"On", "Off"}) == ParameterType::choice); // step 0 is not the off state
    CHECK (typeOf ({"Low-pass", "High-pass"}) == ParameterType::choice);
    CHECK (typeOf ({"12 dB", "24 dB"}) == ParameterType::choice);
    CHECK (typeOf ({"1", "2", "4", "8"}) == ParameterType::choice);
    CHECK (typeOf ({"1/4", "1/8", "1/16"}) == ParameterType::choice);
    CHECK (typeOf ({"1", "2", "3", "4"}) == ParameterType::continuous); // a stepped number
    CHECK (typeOf ({"0.0 %", "33.3 %", "66.7 %", "100.0 %"}) == ParameterType::continuous);
    CHECK (typeOf ({"Saw", "", "Sine"}) == ParameterType::continuous);
    CHECK (typeOf ({"Saw", "Saw", "Sine"}) == ParameterType::continuous);

    juce::StringArray many;
    for (int i = 0; i < 200; ++i)
        many.add ("Wave " + juce::String (i));
    CHECK (typeOf (many) == ParameterType::continuous);

    FakeParameter p;
    p.label = "Hz";
    p.text = [] (float v) { return juce::String (20.0f + 9980.0f * v, 0); }; // unit only in the label
    CHECK (hostedParameterType (p).type == ParameterType::frequency);
    p.label = "";
    CHECK (hostedParameterType (p).type == ParameterType::continuous);
    p.text = [] (float v) { return v <= 0.0f ? juce::String ("Off") : juce::String (9980.0f * v, 0) + " Hz"; };
    CHECK (hostedParameterType (p).type == ParameterType::continuous);
    p.text = [] (float) { return juce::String ("440 Hz"); };
    CHECK (hostedParameterType (p).type == ParameterType::continuous);
}

TEST_CASE ("T-126 AC3 text values set built-in parameters in dB, Hz, kHz, ms, s, % and by choice",
           "[commands][devices][parameters][types][undo]")
{
    Fixture f;
    const auto filter = f.add ("filter");
    const auto delay = f.add ("delay");
    const auto compressor = f.add ("compressor");
    const auto eq = f.add ("eq");

    struct Case
    {
        const std::string& device;
        const char* parameter;
        const char* text;
        double value;
    };
    const Case cases[] = {
        {filter, "cutoff", "1.2 kHz", 1200},
        {filter, "cutoff", "440 Hz", 440},
        {filter, "cutoff", "880", 880}, // the parameter's own unit
        {filter, "cutoff", " 20KHZ ", 20000},
        {filter, "cutoff", "0.02 kHz", 20},
        {filter, "resonance", "2.5", 2.5},
        {filter, "mode", "High-pass", 1},
        {filter, "mode", "low-PASS", 0},
        {delay, "time", "0.25 s", 250},
        {delay, "time", "120 ms", 120},
        {delay, "mix", "40 %", 40},
        {delay, "mix", "55%", 55},
        {compressor, "threshold", "-12.5 dB", -12.5},
        {compressor, "attack", "0.0001 s", 0.1}, // the lowest value, after conversion
        {eq, "mid1Gain", "+3 dB", 3},
        {eq, "mid1Freq", "2 kHz", 2000},
    };
    for (const auto& c : cases)
    {
        INFO (c.parameter << " " << c.text);
        CHECK (near (f.setText (c.device, c.parameter, c.text).at ("value").get<double>(), c.value));
    }

    // The text a parameter reports is accepted and keeps the setting it shows.
    for (const auto& device : {filter, delay, compressor, eq})
    {
        const auto all = f.parameters (device);
        for (const auto& parameter : all)
        {
            INFO (parameter.dump());
            const auto text = parameter.at ("text").get<std::string>();
            CHECK (f.setText (device, parameter.at ("id").get<std::string>(), text).at ("text") == text);
        }
    }

    // One undo step, also for a whole gesture.
    f.setText (filter, "cutoff", "3 kHz");
    f.setText (filter, "cutoff", "4 kHz");
    call (f.dispatcher, "edit.undo");
    for (const auto& [phase, text] : {std::pair{"begin", "5 kHz"}, {"update", "6 kHz"}, {"end", "7 kHz"}})
        call (f.dispatcher, "device.setParameter",
              {{"deviceId", filter},
               {"parameterId", "cutoff"},
               {"text", text},
               {"gesture", {{"id", "drag"}, {"phase", phase}}}});
    call (f.dispatcher, "edit.undo");
    CHECK (call (f.dispatcher, "device.getParameter", {{"deviceId", filter}, {"parameterId", "cutoff"}})
               .at ("parameter")
               .at ("value") == 3000.0);
}

TEST_CASE ("T-126 AC3 bad text and ambiguous input fail with invalid_params and change nothing",
           "[commands][devices][parameters][types]")
{
    Fixture f;
    const auto filter = f.add ("filter");
    const auto delay = f.add ("delay");
    for (const auto* text : {"", "abc", "kHz", "1,2 kHz", "1.2 kHz x", "100 ms", "-6 dB", "50 %", "1e3 Hz", "30 kHz",
                             "19 Hz", "nan", "inf Hz"})
        f.refusedText (filter, "cutoff", text);
    for (const auto* text : {"", "Band-pass", "1", "High"})
        CHECK (f.refusedText (filter, "mode", text).find ("\"Low-pass\", \"High-pass\"") != std::string::npos);
    f.refusedText (filter, "resonance", "2 Hz"); // no unit
    f.refusedText (delay, "time", "3 s");        // 2000 ms at most
    f.refusedText (delay, "time", "3 kHz");

    // Exactly one way of giving the value.
    const json base{{"deviceId", filter}, {"parameterId", "cutoff"}};
    for (const auto& extra : {json{{"text", "500 Hz"}, {"value", 500}}, json{{"text", "500 Hz"}, {"normalized", 0.5}},
                              json{{"value", 500}, {"normalized", 0.5}},
                              json{{"text", "500 Hz"}, {"value", 500}, {"normalized", 0.5}}, json::object()})
    {
        auto params = base;
        params.update (extra);
        f.refused (params, "params.value");
    }
}

TEST_CASE ("T-126 AC3 text values set VST3 parameters, also a range shown in Hz and kHz",
           "[commands][devices][parameters][types][vst3]")
{
    Fixture f;
    const auto device = f.addVibeTestTypes();
    const auto id = [&] (const char* name) { return f.named (device, name).at ("id").get<std::string>(); };

    CHECK (f.setText (device, id ("Cutoff"), "440 Hz").at ("text") == "440 Hz");
    CHECK (f.setText (device, id ("Cutoff"), "1.2 kHz").at ("text") == "1.20 kHz");
    CHECK (f.setText (device, id ("Cutoff"), "2500").at ("text") == "2.50 kHz"); // the label's unit
    CHECK (f.setText (device, id ("Time"), "0.75 s").at ("value") == 750.0);
    CHECK (f.setText (device, id ("Mode"), "band-pass").at ("text") == "Band-pass");
    CHECK (f.setText (device, id ("Drive"), "off").at ("text") == "Off");
    call (f.dispatcher, "edit.undo");
    CHECK (f.named (device, "Drive").at ("text") == "On");

    f.refusedText (device, id ("Cutoff"), "50 kHz");
    f.refusedText (device, id ("Cutoff"), "bright");
    f.refusedText (device, id ("Cutoff"), "5 ms");
    f.refusedText (device, id ("Time"), "3 s");
    f.refusedText (device, id ("Mode"), "Notch");
}

TEST_CASE ("T-126 AC3 a hosted text is accepted only if the plugin shows the result as requested",
           "[parameters][types]")
{
    using vibe::model::detail::hostedNormalizedForText;
    FakeParameter p;
    p.label = "dB";
    p.text = [] (float v)
    { return v <= 0.0f ? juce::String ("-inf dB") : juce::String (-60.0f + 72.0f * v, 1) + " dB"; };
    p.parse = [] (const juce::String& t) { return t.startsWith ("-inf") ? 0.0f : (t.getFloatValue() + 60.0f) / 72.0f; };
    CHECK (hostedNormalizedForText (p, "-inf dB") == 0.0f);
    const auto minus6 = hostedNormalizedForText (p, "-6 dB");
    REQUIRE (minus6.has_value());
    CHECK (near (static_cast<double> (*minus6), 0.75));
    CHECK_FALSE (hostedNormalizedForText (p, "20 dB").has_value());
    CHECK_FALSE (hostedNormalizedForText (p, "6 Hz").has_value());
    CHECK_FALSE (hostedNormalizedForText (p, "loud").has_value());
    p.parse = nullptr; // no text parser: always 0
    CHECK_FALSE (hostedNormalizedForText (p, "-6 dB").has_value());
}

TEST_CASE ("T-126 AC3 a text longer than a VST3 string never reaches the plugin", "[parameters][types]")
{
    using vibe::model::detail::hostedNormalizedForText;
    // One character outside the basic plane (U+1D11E) is two UTF-16 units.
    const auto clef = juce::String::charToString (static_cast<juce::juce_wchar> (0x1d11e));
    const auto letters = [] (int count) { return juce::String::repeatedString ("a", count); };

    juce::String shown;
    juce::StringArray received;
    FakeParameter p;
    p.text = [&shown] (float) { return shown; };
    p.parse = [&received] (const juce::String& t)
    {
        received.add (t);
        return 0.25f;
    };
    const auto accepted = [&] (const juce::String& text)
    {
        shown = text; // the plugin would show it as requested, so only the length decides
        received.clear();
        return hostedNormalizedForText (p, text).has_value();
    };

    for (const auto& text : {letters (127), letters (125) + clef}) // 127 units
    {
        CHECK (accepted (text));
        CHECK (received == juce::StringArray (text));
    }
    for (const auto& text : {letters (128), letters (126) + clef, letters (100000)}) // 126 + clef: 127 characters
    {
        CHECK_FALSE (accepted (text));
        CHECK (received.isEmpty());
    }
}

TEST_CASE ("T-126 AC3 a too long text for a VST3 parameter fails with invalid_params",
           "[commands][devices][parameters][types][vst3]")
{
    Fixture f;
    const auto device = f.addVibeTestTypes();
    const auto cutoff = f.named (device, "Cutoff").at ("id").get<std::string>();
    const auto time = f.named (device, "Time").at ("id").get<std::string>();
    const auto padded = [] (std::size_t length, const std::string& end)
    { return std::string (length - end.size(), '0') + end; };

    CHECK (f.setText (device, cutoff, padded (127, "440 Hz")).at ("text") == "440 Hz");
    CHECK (f.setText (device, time, padded (127, "750 ms")).at ("value") == 750.0);
    f.refusedText (device, cutoff, padded (128, "500 Hz"));
    f.refusedText (device, time, padded (128, "500 ms")); // has a plain value: not accepted that way either
    f.refusedText (device, cutoff, std::string (126, 'a') + "\xf0\x9d\x84\x9e");
}

TEST_CASE ("T-126 analysis.audition takes parameter values as text", "[commands][audition][parameters][types]")
{
    Fixture f;
    const auto result =
        call (f.dispatcher, "analysis.audition",
              {{"pluginId", "filter"},
               {"parameters",
                {{{"parameterId", "mode"}, {"text", "High-pass"}}, {{"parameterId", "cutoff"}, {"text", "1.2 kHz"}}}}});
    CHECK (result.at ("parameters")[0].at ("text") == "High-pass");
    CHECK (result.at ("parameters")[1].at ("value") == 1200.0);

    const auto bad = f.dispatcher.dispatch (
        "analysis.audition",
        {{"pluginId", "filter"}, {"parameters", json::array ({{{"parameterId", "mode"}, {"text", "Notch"}}})}});
    REQUIRE_FALSE (bad.ok());
    CHECK (bad.error().data.at ("path") == "params.parameters[0].text");
}
