#pragma once

#include <string>

namespace vibe::app
{
/** The two kinds of the desktop app (T-221), chosen when it is built (CMake: VIBE_CHANNEL), never at run time. */
enum class Channel
{
    /** For users: no DevTools in any way, no engine messages in the page's console. */
    production,
    /** For the PM's tests: DevTools in the Help menu (Windows), engine errors in their console. */
    staging,
};

/** What this executable was built as. */
[[nodiscard]] Channel buildChannel();

/** "production" or "staging". */
[[nodiscard]] const char* channelName (Channel channel);

/** The version as the app shows it: "0.1.0" for users, "0.1.0 (staging)" for the staging app. */
[[nodiscard]] std::string displayVersion (Channel channel);
} // namespace vibe::app
