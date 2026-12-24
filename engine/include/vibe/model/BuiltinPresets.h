#pragma once

#include <span>
#include <string_view>

namespace vibe::model
{
/** A parameter value in a built-in preset: the readable parameter id and the plain value (a choice by its index). */
struct BuiltinPresetValue
{
    std::string_view parameterId;
    double value = 0.0;
};

/** A factory preset of a built-in device (T-128). Loading it sets every parameter of the device: the listed ones to
    their value, all others to their default. */
struct BuiltinPreset
{
    std::string_view name;
    std::span<const BuiltinPresetValue> values;
};

/** The synth's presets; the first one ("Init") is the default sound. */
[[nodiscard]] std::span<const BuiltinPreset> synthPresets();

/** The drum synth's kits (T-145, DrumSynthKits.cpp); the first one ("Init") is the default sound. */
[[nodiscard]] std::span<const BuiltinPreset> drumSynthPresets();
} // namespace vibe::model
