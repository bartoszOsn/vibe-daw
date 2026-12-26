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
#include <set>
#include <span>
#include <utility>

namespace vibe::model
{
namespace
{
constexpr double floorDb = analysis::LiveSpectrum::floorDb;
constexpr double fallbackSampleRate = 48000.0;
/** capture() answers with what it has after this time (a device that delivers far slower than real time). */
constexpr std::chrono::seconds maxCaptureTime{2};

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
           data.gainReductionDb.value_or (0.0) <= 0.0 && (!data.drumHits || data.drumHits->empty());
}

/** The highest absolute sample in both channels. */
float peakOf (std::span<const float> left, std::span<const float> right)
{
    float peak = 0.0f;
    for (const auto channel : {left, right})
        for (const auto sample : channel)
            if (std::isfinite (sample))
                peak = std::max (peak, std::abs (sample));
    return peak;
}

audio::BuiltinCompressorPlugin* compressorOf (tracktion::Plugin* device)
{
    return dynamic_cast<audio::BuiltinCompressorPlugin*> (device);
}

audio::BuiltinDrumSynthPlugin* drumSynthOf (tracktion::Plugin* device)
{
    return dynamic_cast<audio::BuiltinDrumSynthPlugin*> (device);
}

std::vector<schema::LiveDrumHit> drumHitsOf (const audio::BuiltinDrumSynthPlugin::Hits& hits)
{
    using schema::DrumSynthDrum;
    // In the order of audio::Drum.
    static constexpr std::array<DrumSynthDrum, audio::numDrums> drums{
        DrumSynthDrum::kick,    DrumSynthDrum::snare,  DrumSynthDrum::clap,    DrumSynthDrum::closedHat,
        DrumSynthDrum::openHat, DrumSynthDrum::lowTom, DrumSynthDrum::highTom, DrumSynthDrum::cymbal};
    std::vector<schema::LiveDrumHit> result;
    for (std::size_t i = 0; i < drums.size(); ++i)
        if (hits[i] > 0.0f)
            result.push_back ({drums[i], std::clamp<std::int64_t> (std::llround (hits[i] * 127.0f), 1, 127)});
    return result;
}

/** Turns what a device notes for its watchers on or off. */
void setNoting (tracktion::Plugin* device, bool on)
{
    if (auto* compressor = compressorOf (device))
        compressor->watchGainReduction (on);
    else if (auto* drumSynth = drumSynthOf (device))
        drumSynth->watchHits (on);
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
    setNoting (source.device, true);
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
        setNoting (source->device, false);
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
    if (found->second.owners.empty() && !found->second.captured)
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
    endIf ([] (const LiveTarget&, const Watch& watch) { return watch.owners.empty() && !watch.captured; });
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
    auto ended = endIf ([this] (const LiveTarget& target, const Watch&) { return !exists (target); });
    if (auto* taps = deviceTaps (edit.engine))
        taps->dropUnused (edit,
                          [this]
                          {
                              std::set<tracktion::EditItemID> devices;
                              const auto add = [&devices] (tracktion::PluginList& plugins)
                              {
                                  for (const auto* device : devicePlugins (plugins))
                                      devices.insert (device->itemID);
                              };
                              for (auto* track : displayChannels (edit))
                                  add (track->pluginList);
                              add (edit.getMasterPluginList());
                              return devices;
                          });
    return ended;
}

std::vector<LiveWatches::Ended> LiveWatches::endAll()
{
    JUCE_ASSERT_MESSAGE_THREAD
    return endIf ([] (const LiveTarget&, const Watch&) { return true; });
}

std::size_t LiveWatches::latencyOf (const Source& source) const
{
    if (!source.hasInput)
        return 0;
    const auto latency = std::max (0.0, std::round (source.device->getLatencySeconds() * spectrum->sampleRate()));
    return std::min (static_cast<std::size_t> (spectrum->fftSize()), static_cast<std::size_t> (latency));
}

bool LiveWatches::listen (Watch& watch, const Source& source)
{
    attach (watch, source);
    if (watch.tap == nullptr)
        return false;
    for (auto& channel : fresh)
        channel.clear();
    const auto frames = static_cast<std::size_t> (watch.tap->read (fresh));
    if (frames == 0)
        return false;

    const auto rate = watch.tap->sampleRate() > 0.0 ? watch.tap->sampleRate() : fallbackSampleRate;
    if (spectrum == nullptr || !juce::exactlyEqual (spectrum->sampleRate(), rate))
        spectrum = std::make_unique<analysis::LiveSpectrum> (rate);

    const auto latency = latencyOf (source);
    const auto dropped = watch.tap->takeDroppedPeaks();
    auto* const compressor = compressorOf (source.device);
    const auto reduction = compressor != nullptr ? compressor->takeGainReductionDb() : 0.0f;
    auto* const drumSynth = drumSynthOf (source.device);
    const auto hits = drumSynth != nullptr ? drumSynth->takeHits() : audio::BuiltinDrumSynthPlugin::Hits{};
    // One window for the output, and as much again for an input that the device delays.
    const auto kept = 2 * static_cast<std::size_t> (spectrum->fftSize());

    const auto add = [&] (Heard& heard)
    {
        for (std::size_t i = 0; i < heard.history.size(); ++i)
        {
            auto& channel = heard.history[i];
            channel.insert (channel.end(), fresh[i].begin(), fresh[i].end());
            if (const auto needed = kept + frames; channel.size() < needed)
                channel.insert (channel.begin(), needed - channel.size(), 0.0f);
        }
        const auto peak = [&] (audio::SignalTap::Channel left, audio::SignalTap::Channel right, std::size_t delay)
        {
            const auto news = [&] (audio::SignalTap::Channel channel)
            {
                const std::span<const float> samples (heard.history[channel]);
                return samples.subspan (samples.size() - delay - frames, frames);
            };
            return peakOf (news (left), news (right));
        };
        heard.peaks.output = std::max ({heard.peaks.output, dropped.output,
                                        peak (audio::SignalTap::outputLeft, audio::SignalTap::outputRight, 0)});
        if (source.hasInput)
            heard.peaks.input = std::max ({heard.peaks.input, dropped.input,
                                           peak (audio::SignalTap::inputLeft, audio::SignalTap::inputRight, latency)});
        for (auto& channel : heard.history)
            channel.erase (channel.begin(), channel.end() - static_cast<std::ptrdiff_t> (kept));
        heard.gainReductionDb = std::max (heard.gainReductionDb, reduction);
        for (std::size_t i = 0; i < hits.size(); ++i)
            heard.drumHits[i] = std::max (heard.drumHits[i], hits[i]);
        heard.frames += frames;
    };
    add (watch.stream);
    if (watch.captured)
        add (*watch.captured);
    return true;
}

schema::LiveDataParams LiveWatches::measure (Heard& heard, const LiveTarget& target, const Source& source, bool silent)
{
    schema::LiveDataParams data;
    if (silent)
    {
        for (auto& channel : heard.history)
            channel.clear(); // the next sound does not start from an old one
        data.output = silentSignal();
        if (source.hasInput)
            data.input = silentSignal();
    }
    else
    {
        const auto window = static_cast<std::size_t> (spectrum->fftSize());
        for (auto& channel : heard.history) // shorter if the sample rate changed since
            if (channel.size() < 2 * window)
                channel.insert (channel.begin(), 2 * window - channel.size(), 0.0f);
        const auto signalOf =
            [&] (audio::SignalTap::Channel left, audio::SignalTap::Channel right, std::size_t delay, float peak)
        {
            const auto latest = [&] (audio::SignalTap::Channel channel)
            {
                const std::span<const float> samples (heard.history[channel]);
                return samples.subspan (samples.size() - delay - window, window);
            };
            schema::LiveSignal signal;
            signal.peakDb = rounded (audio::levelToMeterDb (peak));
            signal.spectrum = spectrum->measure (latest (left), latest (right));
            std::transform (signal.spectrum.begin(), signal.spectrum.end(), signal.spectrum.begin(), rounded);
            return signal;
        };
        data.output = signalOf (audio::SignalTap::outputLeft, audio::SignalTap::outputRight, 0, heard.peaks.output);
        if (source.hasInput)
            data.input = signalOf (audio::SignalTap::inputLeft, audio::SignalTap::inputRight, latencyOf (source),
                                   heard.peaks.input);
    }

    if (compressorOf (source.device) != nullptr)
        data.gainReductionDb = rounded (static_cast<double> (heard.gainReductionDb));
    if (drumSynthOf (source.device) != nullptr)
        data.drumHits = drumHitsOf (heard.drumHits);
    if (target.kind == LiveTarget::Kind::device)
        data.deviceId = target.id;
    else
        data.trackId = target.id;
    heard.frames = 0;
    heard.peaks = {};
    heard.gainReductionDb = 0.0f;
    heard.drumHits = {};
    return data;
}

void LiveWatches::update (Clock::time_point now, const Sender& send)
{
    JUCE_ASSERT_MESSAGE_THREAD
    std::size_t measured = 0;
    auto entry = watches.upper_bound (lastUpdated);
    for (std::size_t i = 0; i < watches.size() && measured < maxMeasuredPerUpdate; ++i, ++entry)
    {
        if (entry == watches.end())
            entry = watches.begin();
        const auto& target = entry->first;
        auto& watch = entry->second;
        lastUpdated = target;
        const auto source = sourceOf (target);
        if (!source)
            continue; // removeGone() ends it

        if (listen (watch, *source))
            watch.lastSamples = now;
        if (watch.owners.empty())
            continue; // capture() only
        const bool nothingNew = watch.stream.frames == 0;
        if (nothingNew)
        {
            const bool everyoneKnows =
                std::all_of (watch.owners.begin(), watch.owners.end(), [] (const auto& owner) { return owner.second; });
            if (everyoneKnows || (watch.lastSamples && now - *watch.lastSamples < staleAfter))
                continue;
        }
        const auto data = measure (watch.stream, target, *source, nothingNew);

        const bool silent = isSilent (data);
        if (!silent)
            ++measured;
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

std::optional<schema::LiveDataParams> LiveWatches::capture (const LiveTarget& target, const std::function<void()>& wait)
{
    JUCE_ASSERT_MESSAGE_THREAD
    jassert (!capturing);
    const auto first = sourceOf (target);
    if (!first || capturing)
        return std::nullopt;

    /** Ends the capture, and with it the watch if no client has one. */
    struct Scope
    {
        LiveWatches& owner;
        const LiveTarget& captured;
        ~Scope()
        {
            owner.capturing = false;
            const auto entry = owner.watches.find (captured);
            if (entry == owner.watches.end())
                return;
            entry->second.captured.reset();
            if (!entry->second.owners.empty())
                return;
            owner.end (captured, entry->second);
            owner.watches.erase (entry);
        }
    };
    capturing = true;
    const Scope scope{*this, target};

    auto& started = watches[target];
    listen (started, *first); // what a watch has not read yet is older than this call
    started.captured.emplace();

    auto lastSamples = Clock::now();
    const auto deadline = lastSamples + maxCaptureTime;
    std::size_t seen = 0;
    for (;;)
    {
        wait();
        const auto now = Clock::now();
        const auto entry = watches.find (target);
        const auto source = sourceOf (target);
        if (entry == watches.end() || !entry->second.captured || !source)
            return std::nullopt;
        auto& watch = entry->second;
        auto& heard = *watch.captured;

        if (listen (watch, *source))
            watch.lastSamples = now;
        if (heard.frames > seen) // update() may have read them, too
            lastSamples = now;
        seen = heard.frames;

        const bool stopped = now - lastSamples >= staleAfter;
        const bool complete =
            heard.frames > 0 && heard.frames >= static_cast<std::size_t> (spectrum->fftSize()) + latencyOf (*source);
        if (stopped || complete || now >= deadline)
            return measure (heard, target, *source, stopped || heard.frames == 0);
    }
}
} // namespace vibe::model
