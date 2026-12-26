#pragma once

#include "vibe/schema/Commands.h"
#include "vibe/theory/Theory.h"

#include <tracktion_engine/tracktion_engine.h>

#include <optional>
#include <string>
#include <vector>

namespace vibe::model
{
/**
    The key of the song with its changes (T-129, project.get keyChanges).

    Stored as a VIBEKEYCHANGES child of the Edit's state with a KEYCHANGE per change (id, start in beats, root, scale),
    written through the UndoManager. Not Tracktion's pitch sequence: that one always has a key (C from the start), so it
    cannot say "no key", it lacks the pentatonic, blues and chromatic scales, and clips can follow it. A project without
    the child, or with an empty one, has no key.

    A key change holds until the next one starts. There is at most one per start. Nothing here changes notes.

    The functions do not validate their arguments (the command handlers do). Message thread only.
*/

/** Most key changes of a project. */
inline constexpr int maxKeyChanges = 1000;

/** The key changes by start. Entries that this version cannot read (e.g. an unknown scale) are left out. */
[[nodiscard]] std::vector<schema::KeyChange> keyChangesOf (const tracktion::Edit& edit);

[[nodiscard]] std::optional<schema::KeyChange> findKeyChange (const tracktion::Edit& edit, const std::string& id);
/** The key change that starts at `beats` (within a rounding error). */
[[nodiscard]] std::optional<schema::KeyChange> keyChangeStartingAt (const tracktion::Edit& edit, double beats);

/** Sets the key of the change that starts at `beats`, or adds one; `key` gets its usual spelling. Records nothing if
   that key is there. */
schema::KeyChange setKey (tracktion::Edit& edit, double beats, theory::Key key);

/** Moves an existing key change; records nothing if it is there. */
schema::KeyChange moveKeyChange (tracktion::Edit& edit, const std::string& id, double beats);

void removeKeyChange (tracktion::Edit& edit, const std::string& id);
} // namespace vibe::model
