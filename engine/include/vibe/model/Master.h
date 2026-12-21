#pragma once

#include "vibe/model/LiveChanges.h"
#include "vibe/schema/Commands.h"

#include <tracktion_engine/tracktion_engine.h>

#include <string_view>

namespace vibe::model
{
/**
    The master channel (T-049): the sum of all tracks goes through the master's devices, then its pan, then its
    volume, to the output and to offline renders.

    | What    | Where in the Edit                                                                          |
    |---------|--------------------------------------------------------------------------------------------|
    | devices | Edit::getMasterPluginList() (effects only; Devices.h helpers work on it)                   |
    | pan     | a vibe::audio::TrackFaderPlugin, the last plugin of the master plugin list (Mixer.h), added |
    |         | on the first mixer.setPan of the master; its volume stays 0 dB. Same law as a track's pan. |
    | volume  | Tracktion's master VolumeAndPanPlugin (Edit::getMasterVolumePlugin(), IDs::volume as a     |
    |         | Tracktion fader position); its own pan (linear law, +6 dB at the sides) is never changed.  |

    The volume stays in Tracktion's master plugin so that a project saved before T-049 keeps its stored master
    volume (Tracktion's default for a new Edit was -3 dB; new projects start at 0 dB, newProjectMasterVolumeDb).
    Tracktion's AutomatableParameter does not follow undo of its stored value, so setMasterVolumeDb() writes the
    property through the Edit's UndoManager and a MasterVolumeSync keeps the parameter in step (also on undo/redo).

    Clients address the master with the track id masterId ("master"), which can never be a track id (track ids
    are numeric EditItemIDs). Mutating functions record their changes in the Edit's UndoManager and change nothing
    if the value is already set. Message thread only.
*/

/** The id clients use for the master channel (trackId "master"). */
inline constexpr std::string_view masterId = "master";

[[nodiscard]] bool isMasterId (std::string_view trackId) noexcept;

/** Master volume in dB (-100 = -inf .. +6) and pan (-1..1). */
[[nodiscard]] float masterVolumeDb (tracktion::Edit& edit);
[[nodiscard]] float masterPan (tracktion::Edit& edit);

/** Sets the master volume (clamped to -100..+6 dB; -100 = -inf) / pan (through the master pan fader). */
void setMasterVolumeDb (tracktion::Edit& edit, float volumeDb, ChangeMode mode = ChangeMode::undoable);
void setMasterPan (tracktion::Edit& edit, float pan, ChangeMode mode = ChangeMode::undoable);

/** T-101: where the master volume is stored, for gestures (LiveChanges.h). The master pan is the pan of the master
    plugin list's fader (Mixer.h faderPanValue). */
[[nodiscard]] StoredValue masterVolumeValue (tracktion::Edit& edit);

/** The master as reported by project.get. */
[[nodiscard]] schema::Master toSchemaMaster (tracktion::Edit& edit);

/** Initial master volume of a new Edit, in dB: 0 (Tracktion's default, Edit::Options::defaultMasterVolumedB, is
    -3 dB). Use it for every Edit Vibe creates or loads; a loaded Edit keeps its stored master volume. */
inline constexpr float newProjectMasterVolumeDb = 0.0f;

/**
    Keeps the master volume parameter (which Tracktion's audio code reads) in step with the stored master volume,
    so that undo, redo and setMasterVolumeDb() take effect. Owned by model::Project; message thread only.
*/
class MasterVolumeSync final : private juce::ValueTree::Listener
{
public:
    explicit MasterVolumeSync (tracktion::Edit& edit);
    ~MasterVolumeSync() override;
    MasterVolumeSync (const MasterVolumeSync&) = delete;
    MasterVolumeSync& operator= (const MasterVolumeSync&) = delete;

private:
    void valueTreePropertyChanged (juce::ValueTree& tree, const juce::Identifier& property) override;

    tracktion::VolumeAndPanPlugin::Ptr plugin;
    juce::ValueTree state;
};
} // namespace vibe::model
