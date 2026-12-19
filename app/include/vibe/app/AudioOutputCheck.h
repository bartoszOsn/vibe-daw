#pragma once

#include "vibe/schema/Commands.h"

#include <string>

namespace vibe::app
{
/** Outcome of the desktop app's --smoke-test=audio-output check (T-091). */
struct AudioOutputCheck
{
    bool passed = false;
    /** One line for the log: what was opened, or why the check failed. */
    std::string message;
};

/** Checks the audio output reported by transport.get: passes for a real device (isNull false, with a name and a
    type), or for the null device (isNull true) when the host logged why it fell back to it (fallbackReason not
    empty). Fails for a null output without a reason (the system device was never tried) or an inconsistent
    report. */
[[nodiscard]] AudioOutputCheck checkAudioOutput (const schema::AudioOutput& output, const std::string& fallbackReason);
} // namespace vibe::app
