#include "vibe/model/BuiltinPresets.h"

#include "vibe/audio/BuiltinSynth.h"

#include <array>

namespace vibe::model
{
namespace
{
constexpr auto sine = static_cast<double> (audio::SynthWaveform::sine);
constexpr auto triangle = static_cast<double> (audio::SynthWaveform::triangle);
constexpr auto saw = static_cast<double> (audio::SynthWaveform::saw);
constexpr auto square = static_cast<double> (audio::SynthWaveform::square);
constexpr auto bandPass = static_cast<double> (audio::SynthFilterType::bandPass);

using Value = BuiltinPresetValue;

constexpr std::array subBass{
    Value{"osc1Waveform", sine},   Value{"osc1Octave", -1},     Value{"osc1Level", 80},
    Value{"osc2Waveform", square}, Value{"osc2Octave", -1},     Value{"osc2Level", 15},
    Value{"filterCutoff", 400},    Value{"ampEnvSustain", 100}, Value{"ampEnvRelease", 80},
};

constexpr std::array acidBass{
    Value{"osc1Octave", -1},      Value{"osc1Level", 70},       Value{"osc2Level", 0},
    Value{"filterCutoff", 250},   Value{"filterResonance", 5},  Value{"filterEnvAmount", 3.5},
    Value{"filterEnvDecay", 220}, Value{"filterEnvSustain", 0}, Value{"ampEnvSustain", 80},
    Value{"ampEnvRelease", 60},   Value{"level", -3},
};

constexpr std::array pluck{
    Value{"osc1Level", 50},        Value{"osc2Waveform", square}, Value{"osc2Octave", 1},
    Value{"osc2Detune", 5},        Value{"osc2Level", 25},        Value{"filterCutoff", 400},
    Value{"filterResonance", 1.5}, Value{"filterEnvAmount", 4},   Value{"filterEnvAttack", 1},
    Value{"filterEnvDecay", 180},  Value{"filterEnvSustain", 0},  Value{"filterEnvRelease", 180},
    Value{"ampEnvAttack", 1},      Value{"ampEnvDecay", 500},     Value{"ampEnvSustain", 0},
    Value{"ampEnvRelease", 250},
};

constexpr std::array softPad{
    Value{"osc1Detune", -8},         Value{"osc1Level", 45},         Value{"osc2Waveform", saw},
    Value{"osc2Detune", 8},          Value{"osc2Level", 45},         Value{"filterCutoff", 900},
    Value{"filterEnvAmount", 1},     Value{"filterEnvAttack", 1500}, Value{"filterEnvSustain", 100},
    Value{"filterEnvRelease", 1200}, Value{"ampEnvAttack", 600},     Value{"ampEnvSustain", 90},
    Value{"ampEnvRelease", 1200},
};

constexpr std::array brightLead{
    Value{"osc1Waveform", square}, Value{"osc1Detune", -6},       Value{"osc1Level", 40},
    Value{"osc2Waveform", saw},    Value{"osc2Detune", 6},        Value{"osc2Level", 50},
    Value{"filterCutoff", 5000},   Value{"filterResonance", 1.2}, Value{"filterEnvAmount", 1},
    Value{"ampEnvSustain", 85},    Value{"ampEnvRelease", 200},   Value{"level", -2},
};

constexpr std::array softKeys{
    Value{"osc1Waveform", triangle}, Value{"osc1Level", 80},       Value{"osc2Octave", 1},
    Value{"osc2Level", 20},          Value{"filterCutoff", 1500},  Value{"filterEnvAmount", 1.5},
    Value{"filterEnvDecay", 400},    Value{"filterEnvSustain", 0}, Value{"ampEnvAttack", 2},
    Value{"ampEnvDecay", 1500},      Value{"ampEnvSustain", 30},   Value{"ampEnvRelease", 300},
};

constexpr std::array wind{
    Value{"osc1Level", 0},         Value{"osc2Level", 0},
    Value{"noiseLevel", 100},      Value{"filterType", bandPass},
    Value{"filterCutoff", 500},    Value{"filterResonance", 3},
    Value{"filterEnvAmount", 2},   Value{"filterEnvAttack", 2000},
    Value{"filterEnvDecay", 2000}, Value{"filterEnvRelease", 1500},
    Value{"ampEnvAttack", 800},    Value{"ampEnvSustain", 100},
    Value{"ampEnvRelease", 1500},  Value{"level", 6},
};

constexpr std::array presets{
    BuiltinPreset{"Init", {}},
    BuiltinPreset{"Sub Bass", subBass},
    BuiltinPreset{"Acid Bass", acidBass},
    BuiltinPreset{"Pluck", pluck},
    BuiltinPreset{"Soft Pad", softPad},
    BuiltinPreset{"Bright Lead", brightLead},
    BuiltinPreset{"Soft Keys", softKeys},
    BuiltinPreset{"Wind", wind},
};
} // namespace

std::span<const BuiltinPreset> synthPresets()
{
    return presets;
}
} // namespace vibe::model
