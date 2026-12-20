#include "vibe/model/Meters.h"

#include "vibe/audio/LevelMeter.h"
#include "vibe/audio/TrackFader.h"
#include "vibe/model/Mixer.h"
#include "vibe/model/Tracks.h"

#include <algorithm>

namespace vibe::model
{
schema::Meter toSchemaMeter (const audio::LevelReading& reading)
{
    schema::Meter meter;
    meter.peakDb = audio::meterFloorDb;
    meter.rmsDb = audio::meterFloorDb;
    for (std::size_t c = 0; c < reading.peak.size(); ++c)
    {
        schema::MeterChannel channel;
        channel.peakDb = audio::levelToMeterDb (reading.peak[c]);
        channel.rmsDb = audio::levelToMeterDb (reading.rms[c]);
        meter.peakDb = std::max (meter.peakDb, channel.peakDb);
        meter.rmsDb = std::max (meter.rmsDb, channel.rmsDb);
        meter.channels.push_back (channel);
    }
    return meter;
}

schema::MixerMeters readMeters (tracktion::Edit& edit, const audio::LevelMeter* master)
{
    schema::MixerMeters meters;
    for (auto* track : arrangementTracks (edit))
    {
        const auto* fader = findFader (*track);
        const auto meter = toSchemaMeter (fader != nullptr ? fader->meter().read() : audio::LevelReading{});

        schema::TrackMeter trackMeter;
        trackMeter.trackId = track->itemID.toString().toStdString();
        trackMeter.peakDb = meter.peakDb;
        trackMeter.rmsDb = meter.rmsDb;
        trackMeter.channels = meter.channels;
        meters.tracks.push_back (std::move (trackMeter));
    }
    meters.master = toSchemaMeter (master != nullptr ? master->read() : audio::LevelReading{});
    return meters;
}
} // namespace vibe::model
