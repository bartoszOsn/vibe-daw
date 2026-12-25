#include "vibe/app/AppChannel.h"

#include "vibe/EngineInfo.h"

// VIBE_CHANNEL_STAGING: 0 or 1, set for this file by app/CMakeLists.txt.

namespace vibe::app
{
Channel buildChannel()
{
    return VIBE_CHANNEL_STAGING ? Channel::staging : Channel::production;
}

const char* channelName (Channel channel)
{
    return channel == Channel::staging ? "staging" : "production";
}

std::string displayVersion (Channel channel)
{
    std::string version (vibe::versionString());
    return channel == Channel::staging ? version + " (staging)" : version;
}
} // namespace vibe::app
