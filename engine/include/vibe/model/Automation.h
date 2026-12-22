#pragma once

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
    Automation (T-077): Tracktion automation curves (tracktion::AutomationCurve, stored as an AUTOMATIONCURVE child of
    the plugin's state, so they are saved with the Edit and follow undo) on the parameters behind a channel's targets.
    A channel is an arrangement track or the master (track == nullptr).

    | target id                          | kind            | Tracktion parameter                          | curve value
   |
    |------------------------------------|-----------------|----------------------------------------------|-----------------------|
    | "volume"                           | volume          | track: its TrackFaderPlugin's volume carrier; | fader
   position 0..1   | |                                    |                 | master: Tracktion's master volume
   parameter   | (volumeFaderPosition) | | "pan"                              | pan             | the (track's or
   master's) fader's pan carrier | -1..1                 | | "send:<returnTrackId>"             | send            | the
   AuxSendPlugin's "send level"              | fader position 0..1   | | "device:<deviceId>:<parameterId>"  |
   deviceParameter | the device parameter (DeviceParameters.h)     | the parameter's plain | | |                 | |
   value (VST3: 0..1)    |

    Clients see values in the target's unit: dB (-100 = -inf .. +6) for volume and send levels, -1..1 for pan,
    normalized 0..1 for device parameters. Points are given in beats and stored in seconds (Tracktion's curve time);
    plugins that hold automation remap their curves on tempo changes (AutomatableEditItem::remapOnTempoChange), so
    points keep their beat positions like clips.

    Automation never changes a target's own value (the value set with its command): Tracktion writes the values its
    automation plays into attached parameters' stored values, and Vibe puts the command value back at once
    (audio/AutomationState.h). Reports, saved projects and switched-off or removed automation use the own value.

    Disabling automation sets the curve's IDs::bypass (through the UndoManager; Tracktion's CachedValue writes it
    without undo). A curve without points is never bypassed (the flag is removed with the last point).

    Tracktion builds a parameter's automation stream (what playback and renders read) asynchronously after a curve
    change; refreshAutomation() builds them now. The command layer calls it after every undoable command
    (Project::settlePendingChanges) and after undo/redo.

    Mutating functions record their changes in the Edit's UndoManager and do not validate their arguments (command
    handlers do). Message thread only.
*/

/** A resolved automation target of a channel. */
struct AutomationTargetRef
{
    std::string id; ///< target id, e.g. "volume"
    schema::AutomationTargetKind kind = schema::AutomationTargetKind::volume;
    std::string name;
    tracktion::AudioTrack* track = nullptr; ///< the channel's track; nullptr for the master
    /** The parameter whose curve holds the automation; nullptr for a track's volume/pan while the track has no fader
        yet (no automation then; ensureAutomationParameter() creates it). */
    tracktion::AutomatableParameter* parameter = nullptr;
    std::optional<std::string> returnTrackId; ///< kind send
    std::optional<std::string> deviceId;      ///< kind deviceParameter
    std::optional<std::string> parameterId;   ///< kind deviceParameter
};

/** Lowest and highest value of a target kind in the clients' unit (-100..6 dB, -1..1, 0..1). */
[[nodiscard]] double automationMinValue (schema::AutomationTargetKind kind) noexcept;
[[nodiscard]] double automationMaxValue (schema::AutomationTargetKind kind) noexcept;
[[nodiscard]] std::string automationUnit (schema::AutomationTargetKind kind);

/** All targets of a channel (track == nullptr: the master) in listing order: volume, pan, sends, device parameters
    (chain order, parameter order). */
[[nodiscard]] std::vector<AutomationTargetRef> automationTargets (tracktion::Edit& edit, tracktion::AudioTrack* track);

/** The channel's target with this id, or nullopt. */
[[nodiscard]] std::optional<AutomationTargetRef>
findAutomationTarget (tracktion::Edit& edit, tracktion::AudioTrack* track, std::string_view targetId);

/** The target's parameter, creating the track's fader first if the target is a track's volume or pan and the track
    has none (recorded in the UndoManager). Throws std::runtime_error if Tracktion cannot create it. */
tracktion::AutomatableParameter& ensureAutomationParameter (tracktion::Edit& edit, AutomationTargetRef& target);

[[nodiscard]] schema::AutomationTarget toSchemaTarget (const AutomationTargetRef& target);
[[nodiscard]] schema::AutomationLane automationLane (tracktion::Edit& edit, const AutomationTargetRef& target);

/** The channel's automated targets (at least one point) as reported in project.get. */
[[nodiscard]] std::vector<schema::AutomationSummary> automationSummary (tracktion::Edit& edit,
                                                                        tracktion::AudioTrack* track);

/** True unless the target's automation is switched off (a target without points is enabled). */
[[nodiscard]] bool isAutomationEnabled (const AutomationTargetRef& target);

/** The number of points of the target. */
[[nodiscard]] int automationPointCount (const AutomationTargetRef& target);

/** A point in the clients' terms (AutomationPointInput). */
struct AutomationPointValue
{
    double beat = 0.0;
    double value = 0.0; ///< in the target's unit
    double curve = 0.0; ///< -1..1
};

/** Replaces the target's points from `startBeat` to `endBeat` (inclusive, 1e-9 beats tolerance) by `points` (any
    order; equal beats keep their order). Returns false (and records nothing) if the curve would not change.
    ChangeMode::live (T-102, a breakpoint drag in progress) writes the curve outside the undo history;
    automationUndoRecorder() records the gesture's single step later.
    Precondition: the target's parameter exists (ensureAutomationParameter), values in range. */
bool replaceAutomationPoints (tracktion::Edit& edit, const AutomationTargetRef& target, double startBeat,
                              double endBeat, std::vector<AutomationPointValue> points,
                              ChangeMode mode = ChangeMode::undoable);

/**
    T-102: notes the target's curve now (points, switched off or not, the owner's tempo-remap flag; the start of a
    gesture) and returns the function that records the gesture's undo step later: one undo action from the noted
    curve to the curve it then has (none if it is the same), written outside the UndoManager on undo/redo like
    ChangeMode::live. Undo and redo put back the curve's very point entries (ValueTree objects), so undo steps
    recorded before or after the gesture that refer to them keep working. The target is looked up again by `channelId`
   (a track id or "master") and its id when the step is recorded and on undo/redo; a target that no longer exists is
   skipped. Precondition: the target's parameter exists.
*/
[[nodiscard]] GestureUndoRecorder automationUndoRecorder (tracktion::Edit& edit, std::string channelId,
                                                          const AutomationTargetRef& target);

/** The same for target `targetId` of channel `channelId`, looked up now (a gesture that restarts after an
    interleaved undo step, T-102). A target that no longer exists gives a recorder that records nothing. */
[[nodiscard]] GestureUndoRecorder automationUndoRecorder (tracktion::Edit& edit, std::string channelId,
                                                          const std::string& targetId);

/** Removes the target's points from `startBeat` to `endBeat` (inclusive; nullopt = unbounded). Returns false if there
    were none. */
bool removeAutomationPoints (tracktion::Edit& edit, const AutomationTargetRef& target, std::optional<double> startBeat,
                             std::optional<double> endBeat);

/** Switches the target's automation on or off. Returns false if it already was. Precondition: it has points. */
bool setAutomationEnabled (const AutomationTargetRef& target, bool enabled);

/** Builds the automation streams of every parameter whose curve has points or had an active stream, and updates the
    faders' automation state (TrackFaderPlugin::updateAutomationState). Records nothing. No-op while the Edit loads. */
void refreshAutomation (tracktion::Edit& edit);

/** Most points one target may have. */
inline constexpr int maxAutomationPoints = 10000;
} // namespace vibe::model
