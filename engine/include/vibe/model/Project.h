#pragma once

#include "vibe/schema/Commands.h"

#include <tracktion_engine/tracktion_engine.h>

#include <memory>

namespace vibe::model
{
/** Initial settings of a new project. */
struct ProjectSettings
{
    double tempoBpm = 120.0;
    int timeSignatureNumerator = 4;
    int timeSignatureDenominator = 4;
};

/**
    The open project: owns the tracktion::Edit and converts it to the schema `Project` snapshot.

    State changes go through the command layer (engine/commands); handlers use edit() to mutate the
    Edit. Changes made through the Edit's ValueTree/CachedValues are recorded by its UndoManager.

    Threading: create, use and destroy on the JUCE message thread. Must be destroyed before the
    tracktion::Engine it was created from.
*/
class Project final
{
public:
    /** Creates a new empty project (no tracks) with the given tempo and time signature.
        The undo history is empty. */
    static std::unique_ptr<Project> createEmpty (tracktion::Engine& engine, const ProjectSettings& settings = {});

    /** Takes ownership of an existing Edit. Prefer createEmpty(). */
    explicit Project (std::unique_ptr<tracktion::Edit> edit);
    ~Project();

    Project (const Project&) = delete;
    Project& operator= (const Project&) = delete;

    [[nodiscard]] tracktion::Edit& edit() noexcept { return *trackEdit; }
    [[nodiscard]] const tracktion::Edit& edit() const noexcept { return *trackEdit; }

    [[nodiscard]] juce::UndoManager& undoManager() noexcept { return trackEdit->getUndoManager(); }

    /** Snapshot as returned by `project.get`. Deterministic for a given Edit state. */
    [[nodiscard]] schema::Project snapshot() const;

private:
    std::unique_ptr<tracktion::Edit> trackEdit;
};
} // namespace vibe::model
