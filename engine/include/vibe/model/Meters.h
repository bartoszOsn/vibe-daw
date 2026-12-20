#pragma once

#include "vibe/schema/Commands.h"

#include <tracktion_engine/tracktion_engine.h>

namespace vibe::audio
{
class LevelMeter;
struct LevelReading;
} // namespace vibe::audio

namespace vibe::model
{
/**
    Level meters of the mixer (T-050), as reported by mixer.getMeters and the mixer.meters notification.

    Track meters are measured post-fader by each track's vibe::audio::TrackFaderPlugin; a track without a fader
    (projects saved before T-047 that were never changed since) reads silence. The master meter is the engine's
    master output meter (vibe::masterOutputMeter()); pass nullptr when there is none (reads silence).
    Return tracks (T-048) will be tracks like any other and appear in `tracks`.

    Reading only loads atomics; it changes nothing. Message thread (walks the Edit's track list).
*/
[[nodiscard]] schema::MixerMeters readMeters (tracktion::Edit& edit, const audio::LevelMeter* master);

/** One meter in dBFS (levels at or below silence as vibe::audio::meterFloorDb). */
[[nodiscard]] schema::Meter toSchemaMeter (const audio::LevelReading& reading);
} // namespace vibe::model
