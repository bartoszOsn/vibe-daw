#pragma once

#include "vibe/analysis/AnalysisRender.h"
#include "vibe/commands/CommandDispatcher.h"

#include <tracktion_engine/tracktion_engine.h>

#include <optional>
#include <string>

/** Shared by analysis.analyze, analysis.audition (AnalysisCommands.cpp) and analysis.masking (MaskingCommand.cpp). */
namespace vibe::commands::analysis_support
{
/** Sample rate of every analysis render (T-063). */
inline constexpr double analyzeSampleRate = 48000.0;

/** Longest range a client may analyse, in seconds of song time; longer material is analysed in parts. T-066: 5 minutes
    keeps one call well inside the MCP server's 55 s request timeout (measured in a Linux Debug build, 3 synth+reverb
    tracks, with a spectrogram: 60 s -> 6.3 s, 300 s -> 31 s, 600 s -> 68 s). */
inline constexpr double maxAnalyzeRangeSeconds = 5.0 * 60.0;

struct BeatRange
{
    double start = 0.0;
    double end = 0.0;
};

[[nodiscard]] CommandFailure invalidParam (const std::string& path, const std::string& reason);

/** The beat range to analyse: the params start and end, or the whole song. Throws invalid_params for an empty,
    reversed, too short (under one sample) or too long range. */
[[nodiscard]] BeatRange analysisRange (tracktion::Edit& edit, std::optional<double> start, std::optional<double> end);

/** Throws the failure of an analysis render. */
void requireRendered (const analysis::AnalysisRenderResult& rendered);
} // namespace vibe::commands::analysis_support
