#include "DrumSynthCommands.h"

#include "ClipCommandSupport.h"

#include "vibe/audio/BuiltinDrumSynth.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/Devices.h"

#include <algorithm>
#include <string>

namespace vibe::commands
{
namespace
{
namespace sc = vibe::schema::commands;

constexpr std::int64_t defaultPoints = 256;
constexpr std::int64_t maxPoints = 2048;

audio::BuiltinDrumSynthPlugin& requireDrumSynth (tracktion::Edit& edit, const std::string& deviceId)
{
    const auto location = model::findDevice (edit, deviceId);
    if (!location)
        throw CommandFailure (ErrorCode::deviceNotFound, "No device with id \"" + deviceId + "\"",
                              nlohmann::json{{"deviceId", deviceId}});
    auto* drumSynth = dynamic_cast<audio::BuiltinDrumSynthPlugin*> (location->plugin);
    if (drumSynth == nullptr)
        throw clip_support::invalidParam ("params.deviceId",
                                          "device \"" + deviceId + "\" is not a drum synth (pluginId \"drumSynth\")");
    return *drumSynth;
}

audio::Drum toDrum (schema::DrumSynthDrum drum)
{
    switch (drum)
    {
    case schema::DrumSynthDrum::kick:
        return audio::Drum::kick;
    case schema::DrumSynthDrum::snare:
        return audio::Drum::snare;
    case schema::DrumSynthDrum::clap:
        return audio::Drum::clap;
    case schema::DrumSynthDrum::closedHat:
        return audio::Drum::closedHat;
    case schema::DrumSynthDrum::openHat:
        return audio::Drum::openHat;
    case schema::DrumSynthDrum::lowTom:
        return audio::Drum::lowTom;
    case schema::DrumSynthDrum::highTom:
        return audio::Drum::highTom;
    case schema::DrumSynthDrum::cymbal:
        return audio::Drum::cymbal;
    }
    return audio::Drum::kick;
}
} // namespace

void registerDrumSynthCommands (CommandDispatcher& dispatcher)
{
    dispatcher.registerHandler<sc::DrumSynthGetWaveform> (
        [] (CommandContext& context, const schema::DrumSynthGetWaveformParams& params)
        {
            const auto& drumSynth = requireDrumSynth (context.requireProject().edit(), params.deviceId);
            const auto points = params.points.value_or (defaultPoints);
            if (points < 1 || points > maxPoints)
                throw clip_support::invalidParam ("params.points", "must be 1..2048");

            const auto drum = toDrum (params.drum);
            const auto samples = drumSynth.renderHit (drum);
            const auto length = static_cast<std::int64_t> (samples.size());

            schema::DrumSynthGetWaveformResult result;
            result.deviceId = params.deviceId;
            result.drum = params.drum;
            result.note = audio::drumNotes[static_cast<std::size_t> (drum)];
            result.lengthMs =
                1000.0 * static_cast<double> (length) / audio::BuiltinDrumSynthPlugin::renderHitSampleRate;
            for (std::int64_t i = 0; i < points; ++i)
            {
                // At least one sample each, also when there are more points than samples.
                const auto from = std::min (i * length / points, length - 1);
                const auto to = std::max (from + 1, (i + 1) * length / points);
                const auto [low, high] = std::minmax_element (samples.begin() + from, samples.begin() + to);
                result.min.push_back (static_cast<double> (*low));
                result.max.push_back (static_cast<double> (*high));
            }
            return result;
        });
}
} // namespace vibe::commands
