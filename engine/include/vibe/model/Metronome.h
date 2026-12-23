#pragma once

#include "vibe/schema/Commands.h"

#include <tracktion_engine/tracktion_engine.h>

namespace vibe::model
{
/**
    Metronome (click) and recording count-in of a project (T-072, transport.setMetronome).

    The click is Tracktion's own click track (tracktion::ClickNode): EditNodeBuilder adds it to the live playback
    graph of the default audio output, after the master channel (master volume and effects do not affect it), and
    never to an offline render graph (project.render, export.audio and analysis renders use
    createNodeForEdit (Edit&), which has no click). It clicks on every beat (a quarter note in Vibe DAW) at the
    tempo map's beat times, with the "big" click on the first beat of each bar of the time signature. Its settings
    are read on the audio thread every block, so changes apply at once during playback.

    Storage: the Edit's CLICKTRACK tree, saved with the project: Tracktion's `active` (enabled), `level` (linear gain,
    which Tracktion clamps to 0.2..1), `emphasiseBars` (always true) and `onlyRecording` (always false), plus
    Vibe's own levelDbProperty() (exact dB as set) and countInBarsProperty(). All writes bypass the UndoManager:
    the settings are not undoable and do not make the project dirty (like play/stop).

    Projects saved before T-072 have no Vibe properties: they open with the click level -6 dB (the default of a new
    project) and no count-in. Tracktion's `level` in them is ignored, since Vibe had no click control then and that
    gain was only seeded from Tracktion's engine-wide last click level.

    Count-in: Tracktion keeps its count-in mode in the engine's property storage (engine-wide, persisted in the
    settings file), not in the Edit, and also reads it outside record() (TransportControl position clamping allows
    positions down to minus the count-in, punch-in ranges). So it is `none` except inside one record() call:
    EngineHost resets it at engine start (a leftover of a crashed run), and transport.record (T-073) wraps
    tracktion::TransportControl::record() in a ScopedCountIn. record() is synchronous: it computes the pre-roll and the
    click range of countInBars bars before the record start (clicks also when the metronome is off) before it
    returns, so the reset afterwards does not shorten the count-in. Plain playback never counts in (as in Ableton
    Live).

    Message thread only.
*/

/** Defaults of a new project (project.new): metronome off, no count-in, -6 dB. */
inline constexpr double defaultMetronomeLevelDb = -6.0;
/** Click level range in dB (schema Metronome.levelDb). The lower bound stays above Tracktion's minimum gain 0.2
    (-14 dB), below which it would clamp. */
inline constexpr double minMetronomeLevelDb = -12.0;
inline constexpr double maxMetronomeLevelDb = 0.0;
inline constexpr int maxCountInBars = 2;

/** CLICKTRACK properties for the exact level in dB and the count-in in bars. */
[[nodiscard]] const juce::Identifier& levelDbProperty();
[[nodiscard]] const juce::Identifier& countInBarsProperty();

/** The settings as reported by transport.get. */
[[nodiscard]] schema::Metronome metronomeOf (tracktion::Edit& edit);

/** The settings of a new project. */
[[nodiscard]] schema::Metronome defaultMetronome();

/** Stores the settings (not recorded in the UndoManager). The caller validates the ranges; out-of-range values
    are clamped. */
void setMetronome (tracktion::Edit& edit, const schema::Metronome& metronome);

/** Brings an Edit's click settings into Vibe's form (called for every Project): accent on the downbeat, click
    during playback and recording, the default output device, and the Vibe properties derived from Tracktion's if
    missing (projects saved before T-072). Records nothing in the UndoManager. */
void initialiseMetronome (tracktion::Edit& edit);

/** Sets Tracktion's (engine-wide) count-in mode from the project's countInBars, so that the next
    TransportControl::record() counts in by that many bars. Prefer ScopedCountIn, which resets it afterwards. */
void applyCountIn (tracktion::Edit& edit);

/** Sets Tracktion's (engine-wide) count-in mode to none. */
void resetCountIn (tracktion::Engine& engine);

/** applyCountIn() for the lifetime of the object, then resetCountIn(). For transport.record (T-073):
    `{ const ScopedCountIn countIn (edit); edit.getTransport().record (false); }`. */
class ScopedCountIn
{
public:
    explicit ScopedCountIn (tracktion::Edit& edit);
    ~ScopedCountIn();

    ScopedCountIn (const ScopedCountIn&) = delete;
    ScopedCountIn& operator= (const ScopedCountIn&) = delete;

private:
    tracktion::Edit& edit;
};
} // namespace vibe::model
