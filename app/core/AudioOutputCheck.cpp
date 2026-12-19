#include "vibe/app/AudioOutputCheck.h"

namespace vibe::app
{
AudioOutputCheck checkAudioOutput (const schema::AudioOutput& output, const std::string& fallbackReason)
{
    const auto description = "'" + output.name + "' (" + output.type + ", " +
                             std::to_string (static_cast<long long> (output.sampleRate)) + " Hz, " +
                             std::to_string (output.bufferSize) + " samples)";

    if (!output.isNull)
    {
        if (output.name.empty() || output.type.empty() || output.sampleRate <= 0.0 || output.bufferSize <= 0)
            return {false, "transport.get reports an incomplete real audio output " + description};
        return {true, "real audio output " + description};
    }

    if (fallbackReason.empty())
        return {false,
                "transport.get reports a null audio output " + description + " but no fallback reason was logged"};
    if (output.type.empty())
        return {false, "no audio output is open, not even the null device (fallback reason: " + fallbackReason + ")"};
    return {true, "null audio output " + description + " after fallback: " + fallbackReason};
}
} // namespace vibe::app
