#pragma once

#include "vibe/commands/Gestures.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace vibe::commands
{
/**
    Previews (T-156, docs/decisions/T-156.md): a change that is heard and seen but not made yet, e.g. notes.humanize
    while its dialog is open. The caller uses the calls of a gesture (Gestures.h): "begin" and "update" show the change,
    "end" makes it, as one ordinary undo step.

    Unlike a gesture, a preview is not part of the project. The dispatcher takes all previews back (Pause) while a
    command runs that records an undo step, undoes, redoes, saves or replaces the project, and shows them again on top
   of the result. So undo steps, saved files and versions never contain one, and other changes do not turn one into a
   step. A preview whose caller disconnects, or that gets no call for previewIdleTimeout, is taken back for good.

    "end" always ends the preview, also when it fails.

    Message thread only.
*/

/** Longer than for a gesture: the user listens to the preview meanwhile. */
inline constexpr std::chrono::minutes previewIdleTimeout{10};

struct Preview
{
    /** Takes the shown change back, exactly. */
    using Restore = std::function<void()>;

    GestureOwner owner = 0;
    std::string id;
    /** The command that shows it. */
    std::string method;
    /** What it changes; every call of the preview must name the same. */
    std::string target;
    /** The parameters it shows; a call with the same ones changes nothing. */
    std::string variant;
    /** Changes the project as it is now, outside the undo history. The project may be another one than at the last
        call: notes or the whole clip may be gone. */
    std::function<Restore()> apply;
    std::chrono::steady_clock::time_point lastCall;
};

class PreviewRegistry final
{
public:
    /** Takes all previews back and shows them again when it is destroyed. May be nested. */
    class Pause final
    {
    public:
        explicit Pause (PreviewRegistry& previews);
        ~Pause();
        Pause (const Pause&) = delete;
        Pause& operator= (const Pause&) = delete;

    private:
        PreviewRegistry& registry;
    };

    [[nodiscard]] bool empty() const noexcept { return previews.empty(); }

    [[nodiscard]] Preview* find (GestureOwner owner, const std::string& id);
    [[nodiscard]] std::size_t countOf (GestureOwner owner) const;

    /** Adds a preview or replaces the one with its owner and id, and shows it (inside a Pause: at its end). */
    void show (Preview preview);

    /** Takes back and removes every preview `which` accepts. Returns their commands. */
    std::vector<std::string> removeIf (const std::function<bool (const Preview&)>& which);

    /** The project is replaced: forgets all previews without changing the old project. Later "update" and "end" calls
        of them are ignored, as for gestures (GestureRegistry::closeForReplacement). */
    void closeForReplacement (std::chrono::steady_clock::time_point now);

    /** Like the functions of GestureRegistry with these names. */
    [[nodiscard]] bool isClosedByReplacement (GestureOwner owner, const std::string& id,
                                              std::chrono::steady_clock::time_point now);
    void forgetClosedByReplacement (GestureOwner owner, const std::string& id);

private:
    struct Shown
    {
        Preview preview;
        Preview::Restore restore; ///< empty while it is not shown
    };

    void takeBack();
    void showAgain() noexcept;

    std::vector<Shown> previews; ///< in the order in which they began: each one is shown on top of those before it
    std::map<std::pair<GestureOwner, std::string>, std::chrono::steady_clock::time_point> closedByReplacement;
    int pauses = 0;
};
} // namespace vibe::commands
