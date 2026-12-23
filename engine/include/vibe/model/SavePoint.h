#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace vibe::model
{
/**
    Tracks whether a project differs from its saved state (`dirty` in project.get, T-034).

    Every undo step gets a unique id; the state of the project is identified by the id of the step on top of
    the undo history (0 = no step). Saving remembers that id; the project is dirty whenever the current id
    differs from it. So undoing (or redoing) back to the saved state makes the project clean again, as in
    Ableton Live, while a new step after an undo past the save point drops the saved id with the redo history
    and the project stays dirty until it is saved again.

    The command dispatcher reports steps (stepAdded / undone / redone); project.save calls markSaved(). A new
    or opened project starts clean. Not thread-safe: message thread only, like the Project that owns it.

    The step lists are also the authority over what can be redone. JUCE 8's UndoManager moves the redo history
    to a private stash when a new step drops it, and only replaces that stash when a later step drops a
    non-empty redo history. Rolling back a failed command (undoCurrentTransactionOnly) restores the stash, so
    a failure after an earlier step dropped the redo history brings those dropped steps back into JUCE's redo
    list. JUCE has no public way to empty the stash, so they cannot be removed; instead edit.redo and
    edit.getHistory only offer the redo steps listed here (always the nearest ones in JUCE's redo list), and a
    failed command leaves the history exactly as it was (T-034 review finding 1).

    T-079: a second marker works the same way for project versions: it remembers the step whose state was last
    stored as a version (version.save) or loaded from one (version.switch), so version.switch knows whether the
    current state is already stored in a version or must first be kept as an automatic version. A new project
    starts "unversioned" (its state is in no version).
*/
class SavePoint final
{
public:
    /** A new undo step was recorded on top of the history; the redo history is gone. */
    void stepAdded()
    {
        undoSteps.push_back (nextStepId++);
        redoSteps.clear();
    }

    /** The top undo step was undone. Ignored if no step is known. */
    void undone()
    {
        if (undoSteps.empty())
            return;
        redoSteps.push_back (undoSteps.back());
        undoSteps.pop_back();
    }

    /** The last undone step was redone. Ignored if no step is known. */
    void redone()
    {
        if (redoSteps.empty())
            return;
        undoSteps.push_back (redoSteps.back());
        redoSteps.pop_back();
    }

    /** The number of redo steps that are really part of the history (see the class comment). */
    [[nodiscard]] std::size_t redoStepCount() const noexcept { return redoSteps.size(); }

    /** The project was saved in its current state. `liveChangesOpen`: live gestures (T-101) are open, so the saved
        state is no undo step's state; the project stays dirty until it is saved again. */
    void markSaved (bool liveChangesOpen = false) noexcept
    {
        savedStepId = liveChangesOpen ? notSaved : currentStepId();
    }

    /** T-101: a live gesture changed the project outside the undo history. It stays dirty until it is saved again
        (also if the gesture ends where it started or its step is undone: conservative). */
    void liveChange() noexcept
    {
        savedStepId = notSaved;
        versionStepId = notSaved;
    }

    /** The project no longer matches its saved file, e.g. its state was replaced by a version (T-079). */
    void markUnsaved() noexcept { savedStepId = notSaved; }

    /** T-079: the current state was stored as a version or loaded from one (see markSaved for `liveChangesOpen`). */
    void markVersioned (bool liveChangesOpen = false) noexcept
    {
        versionStepId = liveChangesOpen ? notSaved : currentStepId();
    }

    /** T-079: the current state is not known to be stored in any version. */
    void markUnversioned() noexcept { versionStepId = notSaved; }

    /** T-079: true if the current state differs from the state last stored as or loaded from a version. */
    [[nodiscard]] bool hasUnversionedChanges() const noexcept { return currentStepId() != versionStepId; }

    /** True if the project's state differs from the last saved one (or from the new/opened one). */
    [[nodiscard]] bool isDirty() const noexcept { return currentStepId() != savedStepId; }

private:
    [[nodiscard]] std::uint64_t currentStepId() const noexcept { return undoSteps.empty() ? 0 : undoSteps.back(); }

    std::vector<std::uint64_t> undoSteps; // bottom to top
    std::vector<std::uint64_t> redoSteps; // the next step to redo is at the back
    std::uint64_t nextStepId = 1;
    std::uint64_t savedStepId = 0;

    /** A saved step id no step has. */
    static constexpr std::uint64_t notSaved = ~std::uint64_t{0};

    std::uint64_t versionStepId = notSaved; // T-079
};
} // namespace vibe::model
