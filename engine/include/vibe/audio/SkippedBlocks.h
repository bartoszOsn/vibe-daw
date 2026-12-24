#pragma once

#include <atomic>
#include <cstdint>

namespace vibe::audio
{
/**
    Tells an instrument that the playback graph went on without it: Tracktion does not run a plugin that is bypassed or
    whose track is silenced by mute or solo, and may not tell it so. Its voices would stay as they are and go on when it
    runs again, without the note-offs sent meanwhile. So an instrument drops its voices if skipped() is true.

    Tracktion prepares every plugin in every block (Plugin::prepareForNextBlock), also those it does not run then.
   Nothing is ever skipped if prepared() is not called (a plugin run directly, without a graph). An offline render
   prepares a block several times, but nothing changes during it, so there nothing counts as skipped. Audio thread, no
   locks.
*/
class SkippedBlocks final
{
public:
    /** Call from Plugin::prepareForNextBlock(). */
    void prepared() noexcept { blocks.fetch_add (1, std::memory_order_relaxed); }

    /** Call in every applyToBuffer(), once: true if blocks were prepared but not run since the last call. */
    [[nodiscard]] bool skipped (bool isRendering) noexcept
    {
        const auto now = blocks.load (std::memory_order_relaxed);
        const auto result = !isRendering && now - lastRun > 1; // 0: a further part of the same block
        lastRun = now;
        return result;
    }

private:
    std::atomic<std::uint32_t> blocks{0};
    std::uint32_t lastRun = 0;
};
} // namespace vibe::audio
