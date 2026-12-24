#include "vibe/model/BuiltinPresets.h"

#include <array>

namespace vibe::model
{
namespace
{
// The kits of the drum synth (T-145). The values were set with the analysis tools; targets and measurements are in
// docs/decisions/T-145.md. The kits are equally loud in the pattern of analysis.audition, about 2.5 LU quieter than
// "Init": this keeps them below full scale at velocity 127 with all drums at once and, unlike "Init", also with the
// drums up to 30 ms apart (DrumSynthTests.cpp; the ADR names the limits). Parameters that are not listed (pans) keep
// their default, the centre.
using Value = BuiltinPresetValue;

// One group per drum, its values in the order of the parameter table.
// clang-format off

// After the boomy analogue drum machine of 1980: a long sine kick, a snare with much tone, purely metallic hats.
constexpr std::array analogBoom{
    Value{"kickTune", 49}, Value{"kickSweep", 16}, Value{"kickPitchDecay", 40}, Value{"kickDecay", 1500},
        Value{"kickAttack", 12}, Value{"kickDrive", 25}, Value{"kickVolume", -4},
    Value{"snareTune", 238}, Value{"snareToneDecay", 140}, Value{"snareNoise", 55}, Value{"snareDecay", 180},
        Value{"snareBrightness", 8000}, Value{"snareVolume", 0},
    Value{"clapTone", 1050}, Value{"clapSpread", 11}, Value{"clapDecay", 320}, Value{"clapVolume", -1},
    Value{"closedHatTune", -12}, Value{"closedHatDecay", 120}, Value{"closedHatTone", 7000},
        Value{"closedHatMetal", 100}, Value{"closedHatVolume", 1.5},
    Value{"openHatTune", -12}, Value{"openHatDecay", 800}, Value{"openHatTone", 6500}, Value{"openHatMetal", 100},
        Value{"openHatVolume", -1.5},
    Value{"lowTomTune", 85}, Value{"lowTomSweep", 4}, Value{"lowTomDecay", 700}, Value{"lowTomAttack", 8},
        Value{"lowTomVolume", -5},
    Value{"highTomTune", 165}, Value{"highTomSweep", 4}, Value{"highTomDecay", 500}, Value{"highTomAttack", 8},
        Value{"highTomVolume", -4.5},
    Value{"cymbalTune", 0}, Value{"cymbalDecay", 2000}, Value{"cymbalTone", 4000}, Value{"cymbalMetal", 95},
        Value{"cymbalVolume", -5.5},
};

// After its punchy successor of 1983: a hard click and a fast sweep on the kick, a noisy snare, bright hats.
constexpr std::array analogPunch{
    Value{"kickTune", 52}, Value{"kickSweep", 28}, Value{"kickPitchDecay", 90}, Value{"kickDecay", 480},
        Value{"kickAttack", 70}, Value{"kickDrive", 50}, Value{"kickVolume", -3.5},
    Value{"snareTune", 185}, Value{"snareToneDecay", 130}, Value{"snareNoise", 70}, Value{"snareDecay", 260},
        Value{"snareBrightness", 11000}, Value{"snareVolume", -1.5},
    Value{"clapTone", 1300}, Value{"clapSpread", 10}, Value{"clapDecay", 260}, Value{"clapVolume", -2},
    Value{"closedHatTune", 3}, Value{"closedHatDecay", 130}, Value{"closedHatTone", 8000}, Value{"closedHatMetal", 40},
        Value{"closedHatVolume", -3},
    Value{"openHatTune", 3}, Value{"openHatDecay", 900}, Value{"openHatTone", 7500}, Value{"openHatMetal", 40},
        Value{"openHatVolume", -5.5},
    Value{"lowTomTune", 90}, Value{"lowTomSweep", 9}, Value{"lowTomDecay", 550}, Value{"lowTomAttack", 25},
        Value{"lowTomVolume", -4.5},
    Value{"highTomTune", 165}, Value{"highTomSweep", 9}, Value{"highTomDecay", 420}, Value{"highTomAttack", 25},
        Value{"highTomVolume", -4},
    Value{"cymbalTune", 4}, Value{"cymbalDecay", 3000}, Value{"cymbalTone", 4500}, Value{"cymbalMetal", 40},
        Value{"cymbalVolume", -7},
};

// A dry drum kit: little pitch sweep, long toms and crash, hats and cymbal mostly noise, panned as the drummer hears
// it.
constexpr std::array acousticStudio{
    Value{"kickTune", 62}, Value{"kickSweep", 8}, Value{"kickPitchDecay", 40}, Value{"kickDecay", 480},
        Value{"kickAttack", 100}, Value{"kickDrive", 40}, Value{"kickVolume", -1.5},
    Value{"snareTune", 200}, Value{"snareToneDecay", 260}, Value{"snareNoise", 65}, Value{"snareDecay", 380},
        Value{"snareBrightness", 10000}, Value{"snareVolume", -3},
    Value{"clapTone", 1500}, Value{"clapSpread", 14}, Value{"clapDecay", 140}, Value{"clapVolume", -3},
    Value{"closedHatTune", 7}, Value{"closedHatDecay", 80}, Value{"closedHatTone", 5500}, Value{"closedHatMetal", 25},
        Value{"closedHatVolume", -2}, Value{"closedHatPan", -25},
    Value{"openHatTune", 7}, Value{"openHatDecay", 1100}, Value{"openHatTone", 5000}, Value{"openHatMetal", 25},
        Value{"openHatVolume", -8.5}, Value{"openHatPan", -25},
    Value{"lowTomTune", 95}, Value{"lowTomSweep", 3}, Value{"lowTomDecay", 900}, Value{"lowTomAttack", 45},
        Value{"lowTomVolume", -6}, Value{"lowTomPan", 30},
    Value{"highTomTune", 160}, Value{"highTomSweep", 3}, Value{"highTomDecay", 700}, Value{"highTomAttack", 45},
        Value{"highTomVolume", -5.5}, Value{"highTomPan", -15},
    Value{"cymbalTune", 5}, Value{"cymbalDecay", 4500}, Value{"cymbalTone", 2500}, Value{"cymbalMetal", 25},
        Value{"cymbalVolume", -10}, Value{"cymbalPan", 30},
};

// Short, dull and worn: a driven kick, a dark snare, hats and cymbal tuned far down.
constexpr std::array loFiDust{
    Value{"kickTune", 66}, Value{"kickSweep", 10}, Value{"kickPitchDecay", 60}, Value{"kickDecay", 320},
        Value{"kickAttack", 15}, Value{"kickDrive", 60}, Value{"kickVolume", -2.8},
    Value{"snareTune", 165}, Value{"snareToneDecay", 140}, Value{"snareNoise", 50}, Value{"snareDecay", 190},
        Value{"snareBrightness", 3000}, Value{"snareVolume", 2},
    Value{"clapTone", 850}, Value{"clapSpread", 16}, Value{"clapDecay", 180}, Value{"clapVolume", -1},
    Value{"closedHatTune", -19}, Value{"closedHatDecay", 60}, Value{"closedHatTone", 3000},
        Value{"closedHatMetal", 100}, Value{"closedHatVolume", 0},
    Value{"openHatTune", -19}, Value{"openHatDecay", 350}, Value{"openHatTone", 3000}, Value{"openHatMetal", 100},
        Value{"openHatVolume", -4.5},
    Value{"lowTomTune", 80}, Value{"lowTomSweep", 4}, Value{"lowTomDecay", 350}, Value{"lowTomAttack", 10},
        Value{"lowTomVolume", -3},
    Value{"highTomTune", 130}, Value{"highTomSweep", 4}, Value{"highTomDecay", 280}, Value{"highTomAttack", 10},
        Value{"highTomVolume", -2},
    Value{"cymbalTune", -14}, Value{"cymbalDecay", 1400}, Value{"cymbalTone", 1500}, Value{"cymbalMetal", 85},
        Value{"cymbalVolume", -9},
};

// For hard techno: the most driven kick, with a long sweep, a bright snare, a long clap.
constexpr std::array hardIndustrial{
    Value{"kickTune", 46}, Value{"kickSweep", 36}, Value{"kickPitchDecay", 150}, Value{"kickDecay", 750},
        Value{"kickAttack", 100}, Value{"kickDrive", 68}, Value{"kickVolume", -7.3},
    Value{"snareTune", 230}, Value{"snareToneDecay", 120}, Value{"snareNoise", 75}, Value{"snareDecay", 360},
        Value{"snareBrightness", 14000}, Value{"snareVolume", -3.8},
    Value{"clapTone", 1700}, Value{"clapSpread", 8}, Value{"clapDecay", 420}, Value{"clapVolume", -6.8},
    Value{"closedHatTune", 5}, Value{"closedHatDecay", 80}, Value{"closedHatTone", 9000}, Value{"closedHatMetal", 80},
        Value{"closedHatVolume", -0.8},
    Value{"openHatTune", 5}, Value{"openHatDecay", 450}, Value{"openHatTone", 8500}, Value{"openHatMetal", 80},
        Value{"openHatVolume", -2.8},
    Value{"lowTomTune", 70}, Value{"lowTomSweep", 14}, Value{"lowTomDecay", 600}, Value{"lowTomAttack", 70},
        Value{"lowTomVolume", -6.3},
    Value{"highTomTune", 125}, Value{"highTomSweep", 14}, Value{"highTomDecay", 480}, Value{"highTomAttack", 70},
        Value{"highTomVolume", -6.3},
    Value{"cymbalTune", 2}, Value{"cymbalDecay", 2200}, Value{"cymbalTone", 5000}, Value{"cymbalMetal", 75},
        Value{"cymbalVolume", -6.3},
};

// Very short and dry, with a high snare and high toms, for fast or sparse patterns.
constexpr std::array tightMinimal{
    Value{"kickTune", 56}, Value{"kickSweep", 28}, Value{"kickPitchDecay", 40}, Value{"kickDecay", 320},
        Value{"kickAttack", 50}, Value{"kickDrive", 65}, Value{"kickVolume", -3.5},
    Value{"snareTune", 270}, Value{"snareToneDecay", 70}, Value{"snareNoise", 55}, Value{"snareDecay", 110},
        Value{"snareBrightness", 12000}, Value{"snareVolume", -1},
    Value{"clapTone", 2000}, Value{"clapSpread", 6}, Value{"clapDecay", 110}, Value{"clapVolume", -4},
    Value{"closedHatTune", 12}, Value{"closedHatDecay", 35}, Value{"closedHatTone", 9500}, Value{"closedHatMetal", 60},
        Value{"closedHatVolume", 0}, Value{"closedHatPan", 10},
    Value{"openHatTune", 12}, Value{"openHatDecay", 180}, Value{"openHatTone", 9000}, Value{"openHatMetal", 60},
        Value{"openHatVolume", -2}, Value{"openHatPan", 10},
    Value{"lowTomTune", 120}, Value{"lowTomSweep", 5}, Value{"lowTomDecay", 200}, Value{"lowTomAttack", 40},
        Value{"lowTomVolume", -4},
    Value{"highTomTune", 215}, Value{"highTomSweep", 5}, Value{"highTomDecay", 160}, Value{"highTomAttack", 40},
        Value{"highTomVolume", -3.5},
    Value{"cymbalTune", 8}, Value{"cymbalDecay", 800}, Value{"cymbalTone", 6000}, Value{"cymbalMetal", 60},
        Value{"cymbalVolume", -8},
};
// clang-format on

constexpr std::array kits{
    BuiltinPreset{"Init", {}},
    BuiltinPreset{"Analog Boom", analogBoom},
    BuiltinPreset{"Analog Punch", analogPunch},
    BuiltinPreset{"Acoustic Studio", acousticStudio},
    BuiltinPreset{"Lo-Fi Dust", loFiDust},
    BuiltinPreset{"Hard Industrial", hardIndustrial},
    BuiltinPreset{"Tight Minimal", tightMinimal},
};
} // namespace

std::span<const BuiltinPreset> drumSynthPresets()
{
    return kits;
}
} // namespace vibe::model
