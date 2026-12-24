#include "vibe/model/LiveWatches.h"

#include "vibe/EngineHost.h"
#include "vibe/analysis/LiveSpectrum.h"
#include "vibe/audio/BuiltinEffects.h"
#include "vibe/audio/LevelMeter.h"
#include "vibe/audio/TrackFader.h"
#include "vibe/model/Devices.h"
#include "vibe/model/Master.h"
#include "vibe/model/Mixer.h"
#include "vibe/model/Tracks.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <span>
#include <utility>

namespace vibe::model
{
namespace
{
constexpr double floorDb = analysis::LiveSpectrum::floorDb;
constexpr double fallbackSampleRate = 48000.0;

/** 0.1 dB is finer than any graph shows and keeps the message short. */
double rounded (double db)
{
    return std::round (db * 10.0) / 10.0 + 0.0; // + 0.0: no "-0.0"
}

schema::LiveSignal silentSignal()
{
    schema::LiveSignal signal;
    signal.peakDb = floorDb;
    signal.spectrum.assign (static_cast<std::size_t> (analysis::LiveSpectrum::numBins), floorDb);
    return signal;
}

bool isSilent (const schema::LiveSignal& signal)
{
    return signal.peakDb <= floorDb &&
           std::all_of (signal.spectrum.begin(), signal.spectrum.end(), [] (double level) { return level <= floorDb; });
}

bool isSilent (const schema::LiveDataParams& data)
{
    return isSilent (data.output) && (!data.input || isSilent (*data.input)) &&
           data.gainReductionDb.value_or (0.0) <= 0.0;
}

double peakDb (std::span<const float> left, std::span<const float> right)
{
    float peak = 0.0f;
    for (const auto channel : {left, right})
        for (const auto sample : channel)
            if (std::isfinite (sample))
                peak = std::max (peak, std::abs (sample));
    return rounded (audio::levelToMeterDb (peak));
}

audio::BuiltinCompressorPlugin* compressorOf (tracktion::Plugin* device)
{
    return dynamic_cast<audio::BuiltinCompressorPlugin*> (device);
}
} // namespace

LiveWatches::LiveWatches (tracktion::Edit& editToWatch)
    : edit (editToWatch)
{
    if (auto* taps = deviceTaps (edit.engine))
        taps->add (edit);
}

LiveWatches::~LiveWatches()
{
    endAll();
    if (auto* taps = deviceTaps (edit.engine))
        taps->remove (edit);
}

std::optional<LiveWatches::Source> LiveWatches::sourceOf (const LiveTarget& target) const
{
    Source source;
    if (target.kind == LiveTarget::Kind::device)
    {
        const auto device = findDevice (edit, target.id);
        if (!device)
            return std::nullopt;
        source.device = device->plugin;
        source.hasInput = !isInstrumentDevice (*device->plugin);
        if (auto* taps = deviceTaps (edit.engine))
            source.tap = taps->tapFor (edit, device->plugin->itemID);
        return source;
    }

    if (isMasterId (target.id))
    {
        source.tap = masterSignalTap (edit.engine);
        return source;
    }
    auto* track = findTrack (edit, target.id);
    if (track == nullptr)
        return std::nullopt;
    if (const auto* fader = findFader (*track))
        source.tap = fader->signalTap();
    return source;
}

bool LiveWatches::exists (const LiveTarget& target) const
{
    return sourceOf (target).has_value();
}

void LiveWatches::attach (Watch& watch, const Source& source)
{
    if (auto* compressor = compressorOf (source.device))
        compressor->watchGainReduction (true);
    if (watch.tap == source.tap)
        return;
    if (watch.tap != nullptr)
        watch.tap->stop();
    watch.tap = source.tap;
    if (watch.tap != nullptr)
        watch.tap->start();
}

void LiveWatches::end (const LiveTarget& target, Watch& watch) const
{
    if (watch.tap != nullptr)
        watch.tap->stop();
    if (const auto source = sourceOf (target))
        if (auto* compressor = compressorOf (source->device))
            compressor->watchGainReduction (false);
}

bool LiveWatches::watch (const LiveTarget& target, Owner owner)
{
    JUCE_ASSERT_MESSAGE_THREAD
    const auto source = sourceOf (target);
    jassert (source.has_value());
    if (!source)
        return false;

    const auto existing = watches.find (target);
    if (existing != watches.end() && existing->second.owners.contains (owner))
        return true;
    const auto owned = std::count_if (watches.begin(), watches.end(),
                                      [owner] (const auto& entry) { return entry.second.owners.contains (owner); });
    if (static_cast<std::size_t> (owned) >= maxPerOwner)
        return false;

    auto& watch = watches[target];
    watch.owners.emplace (owner, false);
    attach (watch, *source);
    return true;
}

bool LiveWatches::unwatch (const LiveTarget& target, Owner owner)
{
    JUCE_ASSERT_MESSAGE_THREAD
    const auto found = watches.find (target);
    if (found == watches.end() || found->second.owners.erase (owner) == 0)
        return false;
    if (found->second.owners.empty())
    {
        end (target, found->second);
        watches.erase (found);
    }
    return true;
}

void LiveWatches::releaseOwner (Owner owner)
{
    JUCE_ASSERT_MESSAGE_THREAD
    for (auto& [target, watch] : watches)
        watch.owners.erase (owner);
    endIf ([] (const LiveTarget&, const Watch& watch) { return watch.owners.empty(); });
}

template <typename Predicate>
std::vector<LiveWatches::Ended> LiveWatches::endIf (Predicate&& ended)
{
    std::vector<Ended> result;
    for (auto entry = watches.begin(); entry != watches.end();)
    {
        auto& [target, watch] = *entry;
        if (!ended (target, watch))
        {
            ++entry;
            continue;
        }
        end (target, watch);
        for (const auto& owner : watch.owners)
            result.push_back ({owner.first, target});
        entry = watches.erase (entry);
    }
    return result;
}

std::vector<LiveWatches::Ended> LiveWatches::removeGone()
{
    JUCE_ASSERT_MESSAGE_THREAD
    return endIf ([this] (const LiveTarget& target, const Watch&) { return !exists (target); });
}

std::vector<LiveWatches::Ended> LiveWatches::endAll()
{
    JUCE_ASSERT_MESSAGE_THREAD
    return endIf ([] (const LiveTarget&, const Watch&) { return true; });
}

schema::LiveDataParams LiveWatches::measure (Watch& watch, const Source& source, int newFrames)
{
    auto rate = watch.tap->sampleRate();
    if (!(rate > 0.0))
        rate = fallbackSampleRate;
    if (spectrum == nullptr || !juce::exactlyEqual (spectrum->sampleRate(), rate))
        spectrum = std::make_unique<analysis::LiveSpectrum> (rate);

    // One window for the output, and as much again for an input that the device delays.
    const auto window = static_cast<std::size_t> (spectrum->fftSize());
    const auto kept = 2 * window;
    for (auto& channel : watch.history)
    {
        if (channel.size() < kept)
            channel.insert (channel.begin(), kept - channel.size(), 0.0f);
        channel.erase (channel.begin(), channel.end() - static_cast<std::ptrdiff_t> (kept));
    }
    const auto frames = std::min (static_cast<std::size_t> (newFrames), window);

    const auto signalOf = [&] (audio::SignalTap::Channel left, audio::SignalTap::Channel right, std::size_t delay)
    {
        const auto latest = [&] (audio::SignalTap::Channel channel, std::size_t count)
        { return std::span<const float> (watch.history[channel]).subspan (kept - delay - count, count); };
        schema::LiveSignal signal;
        signal.peakDb = peakDb (latest (left, frames), latest (right, frames));
        signal.spectrum = spectrum->measure (latest (left, window), latest (right, window));
        std::transform (signal.spectrum.begin(), signal.spectrum.end(), signal.spectrum.begin(), rounded);
        return signal;
    };

    schema::LiveDataParams data;
    data.output = signalOf (audio::SignalTap::outputLeft, audio::SignalTap::outputRight, 0);
    if (source.hasInput)
    {
        const auto latency = std::max (0.0, std::round (source.device->getLatencySeconds() * rate));
        data.input = signalOf (audio::SignalTap::inputLeft, audio::SignalTap::inputRight,
                               std::min (window, static_cast<std::size_t> (latency)));
    }
    return data;
}

void LiveWatches::update (Clock::time_point now, const Sender& send)
{
    JUCE_ASSERT_MESSAGE_THREAD
    for (auto& [target, watch] : watches)
    {
        const auto source = sourceOf (target);
        if (!source)
            continue; // removeGone() ends it
        attach (watch, *source);

        const auto frames = watch.tap != nullptr ? watch.tap->read (watch.history) : 0;
        schema::LiveDataParams data;
        if (frames > 0)
        {
            watch.lastSamples = now;
            data = measure (watch, *source, frames);
        }
        else
        {
            const bool everyoneKnows =
                std::all_of (watch.owners.begin(), watch.owners.end(), [] (const auto& owner) { return owner.second; });
            if (everyoneKnows || (watch.lastSamples && now - *watch.lastSamples < staleAfter))
                continue;
            for (auto& channel : watch.history)
                channel.clear(); // the next sound does not start from an old one
            data.output = silentSignal();
            if (source->hasInput)
                data.input = silentSignal();
        }

        if (auto* compressor = compressorOf (source->device))
            data.gainReductionDb = rounded (static_cast<double> (compressor->takeGainReductionDb()));
        if (target.kind == LiveTarget::Kind::device)
            data.deviceId = target.id;
        else
            data.trackId = target.id;

        const bool silent = isSilent (data);
        std::vector<Owner> receivers;
        for (const auto& [owner, knowsSilence] : watch.owners)
            if (!silent || !knowsSilence)
                receivers.push_back (owner);
        if (receivers.empty())
            continue;
        const auto missed = send (data, receivers);
        for (const auto owner : receivers)
            watch.owners[owner] = silent && std::find (missed.begin(), missed.end(), owner) == missed.end();
    }
}
} // namespace vibe::model
