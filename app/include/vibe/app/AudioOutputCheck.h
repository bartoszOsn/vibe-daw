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

/** One log line for --smoke-test=audio-output (T-117 AC1): the device types audio.getDevices reports, as a JSON array
    of {name, devices} (e.g. `[{"devices":2,"name":"Windows Audio"},{"devices":0,"name":"ASIO"}]`), so CI can check
    that a type (ASIO on Windows) is registered even on a machine without such a driver. */
[[nodiscard]] std::string describeAudioDeviceTypes (const schema::AudioDevices& devices);
} // namespace vibe::app
