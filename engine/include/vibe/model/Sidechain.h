#pragma once

#include <tracktion_engine/tracktion_engine.h>

#include <string_view>

namespace vibe::model
{
/**
    Sidechains (T-136, docs/decisions/T-136.md): a device listens to the signal of another channel, its source. Stored
    as the source's id on the device (Tracktion's sidechainSourceID), so it is saved, undone and versioned with it. The
    signal path is in vibe/audio/Sidechain.h.

    A channel is anything with a device chain: a track, return track or group (tracktion::Track*), or the master
    (nullptr). T-139 adds the layers of an instrument (T-137): they have to be found by findSidechainSource(), placed by
    channelAround() (Sidechain.cpp) and listed by the walks in Sidechain.cpp; the rest follows. Message thread only.
*/

/** The channel with this id if it can be a source: a track, return track or group; nullptr otherwise. */
[[nodiscard]] tracktion::Track* findSidechainSource (tracktion::Edit& edit, std::string_view channelId);

/** The device's source, or nullptr. */
[[nodiscard]] tracktion::Track* sidechainSourceOf (tracktion::Plugin& device);

/** Sets the device's source (nullptr: none), with undo; no undo step if it is the current one. The caller has checked
    that the device takes a sidechain (vibe::canTakeSidechain) and that there is no loop (signalReaches()). */
void setSidechainSource (tracktion::Plugin& device, tracktion::Track* source);

/** Removes `source` as the source of every device that listens to it, with undo. For a channel that is deleted. */
void removeSidechainsFrom (tracktion::Edit& edit, const tracktion::Track& source);

/** Removes sidechains that no command would have made: from a source that does not exist, or in a feedback loop (of
   each loop the first one in display order). For a loaded project: an older Vibe ignores sidechains and does not check
    them. */
void removeInvalidSidechains (tracktion::Edit& edit);

/** True if the signal of channel `from` arrives at channel `to` (nullptr: the master), or if they are the same: through
    the groups around it, its sends, and devices that listen to it. A new connection from B to A makes a feedback loop
    exactly if signalReaches (A, B). Bypassed devices count, as they can be switched on. */
[[nodiscard]] bool signalReaches (tracktion::Track* from, tracktion::Track* to);
} // namespace vibe::model
