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
    /*
        T-102 / T-107: a gesture's undo step must not span an ordinary undo step recorded while it is open (an
        automation curve: the interleaved step's actions refer to the curve's state at that moment; a stored value:
        undoing the interleaved step must give back the value it was recorded from, and undoing the gesture the value
        from before the interleaved step). Before such a step (CommandDispatcher: every undoable command other than a
        gesture's own live call, edit.undo/edit.redo, and every gesture the engine closes; T-124: also a live
        mixer.adjust call that has to create a fader, gesture_support::splitOpenGestures) every open gesture is split:
       its step so far is recorded, all of them together as one undo step of their own, and `restartPending` is set; the
       gesture's next call then notes a new start (the state after the interleaved command) before it applies its value
       (gesture_support::applyChange). A gesture's own "end" splits it only if other gestures are split with it. Without
       interleaving a gesture stays one step.
    */
    /** True after a split until the gesture's next call (nothing to record meanwhile; recordUndoStep is empty). */
    bool restartPending = false;
    /** Order of the gestures' start states (GestureRegistry::nextStartSerial): steps recorded together are recorded
        oldest start first, so undoing them restores the oldest start last. */
    std::uint64_t startSerial = 0;
    /** T-124: only for relative changes (mixer.adjust): the values from before the first call by the command's own key,
        which every call's change is added to. A split does not change them, so the next call sets the same values as
        without it, like a call with an absolute value. */
    std::map<std::string, double> startValues;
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

    /** T-124: keeps the start values of a relative gesture that the engine closed because it was idle (nothing to keep
        for others). Its caller may still go on, e.g. after holding a fader for a while; its next call then opens the
        gesture again and must add its change to these values, not to the changed ones. Forgotten when the id ends or
        begins anew, when the caller disconnects, and when the project is replaced; the oldest go first when a caller
        has more than maxOpenGestures. */
    void keepStartValues (const OpenGesture& gesture);

    /** The kept start values of gesture `id` of `owner` for `target`, or nullptr. */
    [[nodiscard]] const std::map<std::string, double>* keptStartValues (GestureOwner owner, const std::string& id,
                                                                        const std::string& target) const;

    void forgetStartValues (GestureOwner owner, const std::string& id);
    void forgetStartValuesOf (GestureOwner owner);

    [[nodiscard]] std::size_t size() const noexcept { return gestures.size(); }

    /** The open gestures that have something to record (split by interleaved undo steps, see OpenGesture), oldest
        start first. */
    [[nodiscard]] std::vector<OpenGesture*> splittable();

    /** A new OpenGesture::startSerial (increasing). */
    [[nodiscard]] std::uint64_t nextStartSerial() noexcept { return ++startCounter; }

    /** The number of open gestures of `owner`. */
    [[nodiscard]] std::size_t countOf (GestureOwner owner) const;

private:
    std::map<std::pair<GestureOwner, std::string>, OpenGesture> gestures;
    /** Gestures closed by a project replacement, with the time of their last call (T-080). */
    std::map<std::pair<GestureOwner, std::string>, std::chrono::steady_clock::time_point> closedByReplacement;
    /** See keepStartValues(). */
    struct KeptStart
    {
        std::string target;
        std::map<std::string, double> values;
        std::uint64_t order = 0;
    };
    std::map<std::pair<GestureOwner, std::string>, KeptStart> keptStarts;
    std::uint64_t startCounter = 0;

    void forgetIdleClosed (std::chrono::steady_clock::time_point now);
};
} // namespace vibe::commands
