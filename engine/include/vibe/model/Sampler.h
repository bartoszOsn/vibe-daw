#pragma once

#include "vibe/audio/BuiltinSampler.h"
#include "vibe/schema/Commands.h"

#include <tracktion_engine/tracktion_engine.h>

#include <string_view>
#include <vector>

namespace vibe::model
{
/**
    The built-in Sampler device (T-045): Vibe's lock-free vibe::audio::BuiltinSamplerPlugin (type "vibeSampler",
    BuiltinSampler.h), catalogue id "sampler" (Devices.h table).

    Its samples ("sounds") are IDs::SOUND children of the plugin's state, recorded in the Edit's UndoManager and saved
    with the Edit. Each SOUND's IDs::source is the project-relative path of a file in the project's audio store
    (`audio/<sha256>.<ext>`, AudioFiles.h), which resolves next to the Edit file like audio clip sources, so a saved
    project does not depend on the imported originals. A sound plays its whole file and fades out at note-off.
    Message thread only.

    The plugin loads its sounds (reads the files once per change) when the message loop runs after a state change;
    setSamplerSounds() and loadPendingSamplerSounds() do it synchronously, so renders and the next command see the
    current sounds.
*/

/** Catalogue id (plugins.list) of the Sampler. */
inline constexpr std::string_view samplerPluginId = "sampler";

/** Most sounds one sampler holds (sampler.setSounds limit). */
inline constexpr int maxSamplerSounds = 64;

/** The plugin as a Sampler, or nullptr. */
[[nodiscard]] audio::BuiltinSamplerPlugin* asSampler (tracktion::Plugin& plugin) noexcept;

/** The sampler's sounds as stored in its state, in order. */
[[nodiscard]] std::vector<schema::SamplerSound> samplerSounds (audio::BuiltinSamplerPlugin& sampler);

/** Replaces all sounds of the sampler (through the Edit's UndoManager) unless they already equal `sounds`; returns
    true if anything changed. Values are stored as given (callers validate them: notes 0..127, lowNote <= highNote,
    gainDb -48..48, at most maxSamplerSounds sounds, audioFile a store path). Loads the new sounds synchronously. */
bool setSamplerSounds (audio::BuiltinSamplerPlugin& sampler, const std::vector<schema::SamplerSound>& sounds);

/** Loads every sampler's changed sounds now (otherwise loaded from the message loop after a state change, e.g.
    from a command, undo/redo or loading an Edit). Records no undo actions. */
void loadPendingSamplerSounds (tracktion::Edit& edit);

/** Re-resolves every sampler's files, e.g. after the folder relative sources resolve in changed; files whose
    resolved path is unchanged are not read again. */
void reloadSamplerFiles (tracktion::Edit& edit);
} // namespace vibe::model
