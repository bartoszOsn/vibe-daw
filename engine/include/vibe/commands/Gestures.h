#pragma once

#include "vibe/model/LiveChanges.h"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace vibe::commands
{
/**
    Live control gestures (T-101, schema type Gesture): commands such as mixer.setVolume take an optional
    `gesture {id, phase}`. "begin"/"update" calls apply their value at once but outside the undo history
    (model::ChangeMode::live); the "end" call applies the final value and records exactly one undo step from the
    value before the gesture (none if it ends where it started). An open gesture whose connection closes, or that
    gets no call for gestureIdleTimeout, is closed by the engine the same way (CommandDispatcher::closeGestures),
    so it leaves at most one undo step. Gesture ids are scoped per caller (GestureOwner).
*/

/** Who opened a gesture: the RPC client id (rpc::RpcServer), 0 for in-process callers and tests. */
using GestureOwner = std::uint64_t;

/** An open gesture closes itself after this long without a call (as if it ended with its current value). */
inline constexpr std::chrono::milliseconds gestureIdleTimeout{30000};

/** Most gestures one caller (connection) may have open at the same time; one more fails with limit_exceeded. Per
    caller, so a client that leaves gestures open cannot block another client's gestures. */
inline constexpr std::size_t maxOpenGestures = 64;

/** Longest gesture id (characters / UTF-8 bytes). */
inline constexpr std::size_t maxGestureIdLength = 128;

struct OpenGesture
{
    GestureOwner owner = 0;
    std::string id;
    /** The command that opened it (project.changed cause when the engine closes it). */
    std::string method;
    /** The value it changes, e.g. "track:3:volume"; every call of the gesture must change the same one. */
    std::string target;
    /** Records the gesture's undo step (from the value before its first call to the current value). */
    model::GestureUndoRecorder recordUndoStep;
    std::chrono::steady_clock::time_point lastCall;
};

/** The open gestures of the open project (CommandContext::gestures()). Message thread only. */
class GestureRegistry final
{
public:
    [[nodiscard]] OpenGesture* find (GestureOwner owner, const std::string& id);

    /** Adds a gesture (the caller checked that its key is free and maxOpenGestures is not reached). */
    OpenGesture& open (OpenGesture gesture);

    /** Removes and returns a gesture. */
    [[nodiscard]] std::optional<OpenGesture> take (GestureOwner owner, const std::string& id);

    /** Removes and returns every gesture `which` accepts, oldest call first. */
    [[nodiscard]] std::vector<OpenGesture> takeIf (const std::function<bool (const OpenGesture&)>& which);

    /** Forgets every gesture without recording anything because the project is replaced (project.open,
        version.switch, version.toggleAB, ...). Their ids are remembered as closed by the replacement, so later
        "update"/"end" calls of those gestures (e.g. a fader drag still in progress in the UI) are ignored instead of
        changing the new project (T-080, isClosedByReplacement). */
    void closeForReplacement (std::chrono::steady_clock::time_point now);

    /** True if gesture `id` of `owner` was closed by a project replacement and has had a call within
        gestureIdleTimeout; refreshes that time, so a drag that keeps sending updates stays ignored. Entries idle for
        longer are forgotten. */
    [[nodiscard]] bool isClosedByReplacement (GestureOwner owner, const std::string& id,
                                              std::chrono::steady_clock::time_point now);

    /** Forgets that gesture `id` of `owner` was closed by a replacement (its "end" arrived, or the id begins anew). */
    void forgetClosedByReplacement (GestureOwner owner, const std::string& id);

    [[nodiscard]] std::size_t size() const noexcept { return gestures.size(); }

    /** The number of open gestures of `owner`. */
    [[nodiscard]] std::size_t countOf (GestureOwner owner) const;

private:
    std::map<std::pair<GestureOwner, std::string>, OpenGesture> gestures;
    /** Gestures closed by a project replacement, with the time of their last call (T-080). */
    std::map<std::pair<GestureOwner, std::string>, std::chrono::steady_clock::time_point> closedByReplacement;

    void forgetIdleClosed (std::chrono::steady_clock::time_point now);
};
} // namespace vibe::commands
