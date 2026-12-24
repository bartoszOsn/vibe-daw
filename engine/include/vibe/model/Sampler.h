#pragma once

#include "vibe/audio/BuiltinSampler.h"
#include "vibe/model/LiveChanges.h"
#include "vibe/schema/Commands.h"

#include <tracktion_engine/tracktion_engine.h>

#include <optional>
#include <string>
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
    project does not depend on the imported originals.
    Message thread only.

    Every sound has an id "s<number>" (T-147), counted up per sampler and not used again for another sound. Sounds of
    projects saved before T-147 have no id in the state: they are reported as "s1", "s2", ... in order, and these ids
   are written into the state in the first undo step that adds or removes sounds, so they stay what they were.

    The plugin loads its sounds (reads the files once per change) when the message loop runs after a state change;
    the functions that change sounds and loadPendingSamplerSounds() do it synchronously, so renders and the next command
   see the current sounds.
*/

/** Catalogue id (plugins.list) of the Sampler. */
inline constexpr std::string_view samplerPluginId = "sampler";

/** Most sounds one sampler holds. */
inline constexpr int maxSamplerSounds = 64;

/** The plugin as a Sampler, or nullptr. */
[[nodiscard]] audio::BuiltinSamplerPlugin* asSampler (tracktion::Plugin& plugin) noexcept;

/** The sampler's sounds as stored in its state, in order. */
[[nodiscard]] std::vector<schema::SamplerSound> samplerSounds (audio::BuiltinSamplerPlugin& sampler);

/** Fingerprint of the sounds (Device.soundsHash); empty without sounds. */
[[nodiscard]] std::string samplerSoundsHash (audio::BuiltinSamplerPlugin& sampler);

/** The audio of a sound, or nullopt if its file is missing or unreadable. */
[[nodiscard]] std::optional<audio::BuiltinSamplerPlugin::LoadedSound>
loadedSamplerSound (audio::BuiltinSamplerPlugin& sampler, std::string_view soundId);

/** The file of a sound, found as the sampler finds it. */
[[nodiscard]] juce::File samplerSoundFile (audio::BuiltinSamplerPlugin& sampler, const schema::SamplerSound& sound);

/** Replaces all sounds of the sampler (through the Edit's UndoManager) unless they already equal `sounds`; returns
    true if anything changed. The ids in `sounds` are ignored: a sound gets the id of a current sound that is equal,
   else of one with the same file, else a new one. Values are stored as given (callers validate them: notes 0..127,
   lowNote <= highNote, gainDb -48..48, at most maxSamplerSounds sounds, audioFile a store path). Loads the new sounds
   synchronously. */
bool setSamplerSounds (audio::BuiltinSamplerPlugin& sampler, std::vector<schema::SamplerSound> sounds);

/** Adds sounds behind the current ones (undoable) and returns them with their new ids. Values as in setSamplerSounds().
 */
std::vector<schema::SamplerSound> addSamplerSounds (audio::BuiltinSamplerPlugin& sampler,
                                                    std::vector<schema::SamplerSound> sounds);

/** Sets the sound with the id `sound.id` to `sound`; writes only the values that differ. */
void updateSamplerSound (audio::BuiltinSamplerPlugin& sampler, const schema::SamplerSound& sound, ChangeMode mode);

/** Where the values of a sound that a gesture can change are stored (LiveChanges.h). */
[[nodiscard]] std::vector<StoredValue> samplerSoundValues (audio::BuiltinSamplerPlugin& sampler,
                                                           std::string_view soundId);

/** Removes the sound with this id (undoable); returns false if there is none. */
bool removeSamplerSound (audio::BuiltinSamplerPlugin& sampler, std::string_view soundId);

/** Loads every sampler's changed sounds now (otherwise loaded from the message loop after a state change, e.g.
    from a command, undo/redo or loading an Edit). Records no undo actions. */
void loadPendingSamplerSounds (tracktion::Edit& edit);

/** Re-resolves every sampler's files, e.g. after the folder relative sources resolve in changed; files whose
    resolved path is unchanged are not read again. */
void reloadSamplerFiles (tracktion::Edit& edit);
} // namespace vibe::model
