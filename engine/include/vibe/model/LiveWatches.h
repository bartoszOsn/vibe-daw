#pragma once

#include "vibe/audio/BuiltinDrumSynth.h"
#include "vibe/audio/SignalTap.h"
#include "vibe/schema/Commands.h"

#include <tracktion_engine/tracktion_engine.h>

#include <array>
#include <chrono>
#include <compare>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace vibe::analysis
{
class LiveSpectrum;
}

namespace vibe::model
{
/** What a client watches (T-127): a device, or a track, group or "master" (masterId). */
struct LiveTarget
{
    enum class Kind
    {
        device,
        track
    };
    Kind kind = Kind::device;
    std::string id;

    auto operator<=> (const LiveTarget&) const = default;
};

/**
    The devices and tracks that clients watch (live.watch, T-127), and the data they get about them (live.data): input
    and output spectrum, peak levels, the compressor's gain reduction, and the hits of a drum synth (T-169). capture()
    measures the same once, without a watch (live.getData).

    The audio thread only copies samples (audio::SignalTap; the compressor notes one number per block, the drum synth
   one per hit), and only for watched targets. update(), called about 30 times per second while there are watches, does
   the rest here on the message thread, once per target however many clients watch it, and for at most
   maxMeasuredPerUpdate of them.

    Per client and target there is at most one watch. A watch ends with unwatch(), with its client (releaseOwner()), and
    when its target is gone (removeGone()) or the project is replaced (endAll()).

    Message thread only. Owned by Project; destroyed before the Edit.
*/
class LiveWatches final
{
public:
    using Clock = std::chrono::steady_clock;
    /** Who watches: commands::CommandContext::caller(). */
    using Owner = std::uint64_t;

    /** Bounds the work and the data one client can ask for. */
    static constexpr std::size_t maxPerOwner = 32;
    /** With more targets than this that have signal, each update measures the next ones in turn, so the cost for the
        message thread is bounded however many clients there are, and the rate of each target falls instead. */
    static constexpr std::size_t maxMeasuredPerUpdate = 8;
    /** Without new samples for this long (as audio::LevelMeter), the target is silent: its track is muted, playback
        has never started or was torn down. Shorter gaps are only blocks longer than the update interval. */
    static constexpr std::chrono::milliseconds staleAfter{250};

    explicit LiveWatches (tracktion::Edit& edit);
    ~LiveWatches();

    LiveWatches (const LiveWatches&) = delete;
    LiveWatches& operator= (const LiveWatches&) = delete;

    /** True if the device or track exists. */
    [[nodiscard]] bool exists (const LiveTarget& target) const;

    /** Starts a watch of an existing target; nothing if the owner has it already. False if the owner has maxPerOwner
        others. */
    [[nodiscard]] bool watch (const LiveTarget& target, Owner owner);
    /** False if the owner had no such watch. */
    bool unwatch (const LiveTarget& target, Owner owner);
    void releaseOwner (Owner owner);

    /** A watch that ended without its client asking for it (live.ended). */
    struct Ended
    {
        Owner owner = 0;
        LiveTarget target;
    };
    /** Ends the watches whose target no longer exists, and frees what deleted devices leave behind. */
    std::vector<Ended> removeGone();
    std::vector<Ended> endAll();

    [[nodiscard]] bool empty() const noexcept { return watches.empty(); }

    /** Sends one message to each of the owners, and returns those that could not take it (too slow). */
    using Sender = std::function<std::vector<Owner> (const schema::LiveDataParams&, const std::vector<Owner>&)>;

    /** Sends the current data of every target that has new samples. A silent target is sent once to each owner, then
       not until it has signal again. */
    void update (Clock::time_point now, const Sender& send);

    /** The data of an existing target from the time of this call: listens until one spectrum window of new samples has
        arrived (about 0.2 s), or none for staleAfter (silence). `wait` is called in between, about every 5 ms; it runs
        a nested message loop, during which update() may be called, but no command. Peak and gain reduction are the
        strongest of the whole time. nullopt if the target went away meanwhile. */
    [[nodiscard]] std::optional<schema::LiveDataParams> capture (const LiveTarget& target,
                                                                 const std::function<void()>& wait);
    [[nodiscard]] bool isCapturing() const noexcept { return capturing; }

private:
    using History = std::array<std::vector<float>, audio::SignalTap::numChannels>;

    /** What has been heard of a target. */
    struct Heard
    {
        History history; ///< the latest samples, by audio::SignalTap::Channel
        // Since the last measurement:
        std::size_t frames = 0;
        audio::SignalTap::Peaks peaks;
        float gainReductionDb = 0.0f;
        audio::BuiltinDrumSynthPlugin::Hits drumHits{};
    };

    struct Watch
    {
        std::map<Owner, bool> owners; ///< true: has been told that the target is silent; empty: capture() only
        std::shared_ptr<audio::SignalTap> tap;
        Heard stream;                  ///< for update()
        std::optional<Heard> captured; ///< for capture()
        std::optional<Clock::time_point> lastSamples;
    };

    /** Where the data of a target comes from now. The objects change while a watch goes on (e.g. moving a track into a
        group creates its plugins anew), so it is looked up every time. */
    struct Source
    {
        std::shared_ptr<audio::SignalTap> tap; ///< nullptr: a track without a fader (as its meter: silent)
        tracktion::Plugin* device = nullptr;
        bool hasInput = false;
    };

    [[nodiscard]] std::optional<Source> sourceOf (const LiveTarget& target) const;
    static void attach (Watch& watch, const Source& source);
    void end (const LiveTarget& target, Watch& watch) const;
    template <typename Predicate>
    std::vector<Ended> endIf (Predicate&& ended);
    /** Takes the new samples from the tap; false if there are none. */
    bool listen (Watch& watch, const Source& source);
    /** The data of what was heard since the last measurement, or silence. */
    [[nodiscard]] schema::LiveDataParams measure (Heard& heard, const LiveTarget& target, const Source& source,
                                                  bool silent);
    /** The samples by which the device delays its input; at most one spectrum window. */
    [[nodiscard]] std::size_t latencyOf (const Source& source) const;

    tracktion::Edit& edit;
    std::map<LiveTarget, Watch> watches;
    LiveTarget lastUpdated;                           ///< update() goes on behind it
    std::unique_ptr<analysis::LiveSpectrum> spectrum; ///< made for the current sample rate
    History fresh;                                    ///< scratch memory of listen()
    bool capturing = false;
};
} // namespace vibe::model
