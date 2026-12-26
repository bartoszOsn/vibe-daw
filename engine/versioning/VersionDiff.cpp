#include "vibe/versioning/VersionDiff.h"

#include "vibe/model/DeviceParameters.h"
#include "vibe/model/Devices.h"
#include "vibe/model/Master.h"
#include "vibe/model/Sampler.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <unordered_map>
#include <utility>

namespace vibe::versioning
{
namespace
{
using Kind = schema::VersionChangeKind;

/** Values closer than this count as equal (beats, dB, pan, BPM, normalized parameter values). */
constexpr double tolerance = 1e-6;

bool differs (double a, double b)
{
    return std::abs (a - b) > tolerance;
}

bool differs (const std::optional<double>& a, const std::optional<double>& b)
{
    if (a.has_value() != b.has_value())
        return true;
    return a && differs (*a, *b);
}

/** A number for descriptions: at most 4 decimals, no trailing zeros ("120", "-6.5", "0.25"). */
std::string number (double value)
{
    if (std::abs (value) < 5e-5)
        value = 0.0; // no "-0"
    char buffer[64];
    std::snprintf (buffer, sizeof (buffer), "%.4f", value);
    std::string text (buffer);
    while (!text.empty() && text.back() == '0')
        text.pop_back();
    if (!text.empty() && text.back() == '.')
        text.pop_back();
    return text;
}

/** A name in quotes for descriptions, shortened to 60 characters (whole UTF-8 sequences). */
std::string quoted (const std::string& name)
{
    constexpr std::size_t maxLength = 60;
    if (name.size() <= maxLength)
        return "\"" + name + "\"";
    auto cut = maxLength;
    while (cut > 0 && (static_cast<unsigned char> (name[cut]) & 0xC0) == 0x80)
        --cut;
    return "\"" + name.substr (0, cut) + "...\"";
}

std::string plural (std::int64_t count, const char* singular, const char* pluralForm)
{
    return std::to_string (count) + " " + (count == 1 ? singular : pluralForm);
}

std::string timeSignatureText (const schema::TimeSignature& signature)
{
    return std::to_string (signature.numerator) + "/" + std::to_string (signature.denominator);
}

double flag (bool value)
{
    return value ? 1.0 : 0.0;
}

/** Where a track's channel is, for descriptions: `track "Bass"` or `the master`. */
struct Channel
{
    std::string id;
    std::string name;
    bool master = false;

    [[nodiscard]] std::string label() const { return master ? std::string ("the master") : "track " + quoted (name); }
    [[nodiscard]] std::string capitalLabel() const
    {
        return master ? std::string ("The master") : "Track " + quoted (name);
    }
};

schema::VersionChange change (Kind kind, const Channel* channel, std::string description)
{
    schema::VersionChange result;
    result.kind = kind;
    result.description = std::move (description);
    if (channel != nullptr)
    {
        result.trackId = channel->id;
        result.trackName = channel->master ? std::string ("Master") : channel->name;
    }
    return result;
}

/**
    The ids of `fromIds` and `toIds` (both in order, same set of ids) that moved: those not in a longest common
    subsequence, so moving one item reports that item only. When two items swap places, either could have moved; the
    one that is earlier in `toIds` (moved up) is reported. Lists longer than `dynamicLimit` fall back to "every
    item whose index changed" (keeps the cost bounded).
*/
std::set<std::string> movedIds (const std::vector<std::string>& fromIds, const std::vector<std::string>& toIds)
{
    std::set<std::string> moved;
    const auto n = fromIds.size();
    if (n != toIds.size())
        return moved;
    if (fromIds == toIds)
        return moved;

    constexpr std::size_t dynamicLimit = 2000;
    if (n > dynamicLimit)
    {
        for (std::size_t i = 0; i < n; ++i)
            if (fromIds[i] != toIds[i])
                moved.insert (toIds[i]);
        return moved;
    }

    // lengths[i][j] = LCS length of fromIds[i..] and toIds[j..].
    std::vector<std::vector<std::uint16_t>> lengths (n + 1, std::vector<std::uint16_t> (n + 1, 0));
    for (std::size_t i = n; i-- > 0;)
        for (std::size_t j = n; j-- > 0;)
            lengths[i][j] = fromIds[i] == toIds[j] ? static_cast<std::uint16_t> (lengths[i + 1][j + 1] + 1)
                                                   : std::max (lengths[i + 1][j], lengths[i][j + 1]);

    std::set<std::string> kept;
    for (std::size_t i = 0, j = 0; i < n && j < n;)
    {
        if (fromIds[i] == toIds[j])
        {
            kept.insert (fromIds[i]);
            ++i;
            ++j;
        }
        else if (lengths[i + 1][j] > lengths[i][j + 1])
            ++i;
        else
            ++j;
    }
    for (const auto& id : toIds)
        if (kept.count (id) == 0)
            moved.insert (id);
    return moved;
}

/** Index of every track and clip of a state, by id. */
struct StateIndex
{
    explicit StateIndex (const DiffState& stateToIndex)
        : state (stateToIndex)
    {
        const auto& tracks = state.project.tracks;
        for (std::size_t i = 0; i < tracks.size(); ++i)
        {
            trackIndex.emplace (tracks[i].id, i);
            for (const auto& clip : tracks[i].clips)
                clips.emplace (clip.id, &clip);
            for (const auto& device : tracks[i].devices)
                deviceNames.emplace (device.id, device.name);
        }
        for (const auto& device : state.project.master.devices)
            deviceNames.emplace (device.id, device.name);
    }

    [[nodiscard]] const schema::Track* track (const std::string& id) const
    {
        const auto it = trackIndex.find (id);
        return it == trackIndex.end() ? nullptr : &state.project.tracks[it->second];
    }

    [[nodiscard]] const schema::Clip* clip (const std::string& id) const
    {
        const auto it = clips.find (id);
        return it == clips.end() ? nullptr : it->second;
    }

    [[nodiscard]] std::string trackName (const std::string& id) const
    {
        const auto* found = track (id);
        return found == nullptr ? id : found->name;
    }

    [[nodiscard]] const std::vector<schema::DeviceParameter>* parameters (const std::string& deviceId) const
    {
        const auto it = state.parameters.find (deviceId);
        return it == state.parameters.end() ? nullptr : &it->second;
    }

    const DiffState& state;
    std::unordered_map<std::string, std::size_t> trackIndex;
    std::unordered_map<std::string, const schema::Clip*> clips;
    std::unordered_map<std::string, std::string> deviceNames;
};

/** Collects the changes and builds the summary. */
class Differ
{
public:
    Differ (const DiffState& fromState, const DiffState& toState)
        : from (fromState)
        , to (toState)
    {
    }

    std::vector<schema::VersionChange> run()
    {
        projectChanges();
        removedTracks();

        const auto& toTracks = to.state.project.tracks;
        // T-123: order is compared among the tracks that are in the same group (or in none) in both states, so moving a
        // group is one change (its tracks come along) and a regrouped track is not also reported as moved.
        std::map<std::string, std::pair<std::vector<std::string>, std::vector<std::string>>> siblings;
        const auto staysInGroup = [] (const schema::Track& track, const StateIndex& other)
        {
            const auto* found = other.track (track.id);
            return found != nullptr && found->parentId == track.parentId;
        };
        for (const auto& track : from.state.project.tracks)
            if (staysInGroup (track, to))
                siblings[track.parentId.value_or ("")].first.push_back (track.id);
        for (const auto& track : toTracks)
            if (staysInGroup (track, from))
                siblings[track.parentId.value_or ("")].second.push_back (track.id);
        std::set<std::string> moved;
        for (const auto& [group, ids] : siblings)
            moved.merge (movedIds (ids.first, ids.second));

        for (std::size_t index = 0; index < toTracks.size(); ++index)
            trackChanges (toTracks[index], index, moved);

        masterChanges();
        return std::move (changes);
    }

private:
    void add (schema::VersionChange item) { changes.push_back (std::move (item)); }

    void projectChanges()
    {
        const auto& a = from.state.project;
        const auto& b = to.state.project;
        if (differs (a.tempoBpm, b.tempoBpm))
        {
            auto item = change (Kind::tempo, nullptr,
                                "Tempo changed from " + number (a.tempoBpm) + " to " + number (b.tempoBpm) + " BPM");
            item.from = a.tempoBpm;
            item.to = b.tempoBpm;
            add (std::move (item));
        }
        if (a.timeSignature.numerator != b.timeSignature.numerator ||
            a.timeSignature.denominator != b.timeSignature.denominator)
        {
            const auto fromText = timeSignatureText (a.timeSignature);
            const auto toText = timeSignatureText (b.timeSignature);
            auto item =
                change (Kind::timeSignature, nullptr, "Time signature changed from " + fromText + " to " + toText);
            item.fromText = fromText;
            item.toText = toText;
            add (std::move (item));
        }
        if (a.loop.enabled != b.loop.enabled)
        {
            auto item = change (Kind::loop, nullptr, b.loop.enabled ? "Loop switched on" : "Loop switched off");
            item.property = "enabled";
            item.from = flag (a.loop.enabled);
            item.to = flag (b.loop.enabled);
            add (std::move (item));
        }
        if (differs (a.loop.start, b.loop.start))
        {
            auto item =
                change (Kind::loop, nullptr,
                        "Loop start moved from beat " + number (a.loop.start) + " to beat " + number (b.loop.start));
            item.property = "start";
            item.from = a.loop.start;
            item.to = b.loop.start;
            add (std::move (item));
        }
        if (differs (a.loop.length, b.loop.length))
        {
            auto item = change (Kind::loop, nullptr,
                                "Loop length changed from " + number (a.loop.length) + " to " + number (b.loop.length) +
                                    " beats");
            item.property = "length";
            item.from = a.loop.length;
            item.to = b.loop.length;
            add (std::move (item));
        }
        keyChanges (a.keyChanges, b.keyChanges);
    }

    /** T-129. */
    void keyChanges (const std::vector<schema::KeyChange>& before, const std::vector<schema::KeyChange>& after)
    {
        const auto find = [] (const std::vector<schema::KeyChange>& list, const std::string& id)
        {
            const auto it = std::find_if (list.begin(), list.end(), [&] (const auto& entry) { return entry.id == id; });
            return it == list.end() ? nullptr : &*it;
        };
        for (const auto& old : before)
        {
            if (find (after, old.id) != nullptr)
                continue;
            auto item =
                change (Kind::keyRemoved, nullptr, "Key " + old.name + " at beat " + number (old.start) + " removed");
            item.from = old.start;
            item.fromText = old.name;
            add (std::move (item));
        }
        for (const auto& now : after)
        {
            const auto* old = find (before, now.id);
            if (old == nullptr)
            {
                auto item =
                    change (Kind::keyAdded, nullptr, "Key " + now.name + " added at beat " + number (now.start));
                item.to = now.start;
                item.toText = now.name;
                add (std::move (item));
                continue;
            }
            if (old->name != now.name)
            {
                auto item =
                    change (Kind::keyChanged, nullptr,
                            "Key at beat " + number (now.start) + " changed from " + old->name + " to " + now.name);
                item.property = "key";
                item.fromText = old->name;
                item.toText = now.name;
                add (std::move (item));
            }
            if (differs (old->start, now.start))
            {
                auto item = change (Kind::keyChanged, nullptr,
                                    "Key " + now.name + " moved from beat " + number (old->start) + " to beat " +
                                        number (now.start));
                item.property = "start";
                item.from = old->start;
                item.to = now.start;
                add (std::move (item));
            }
        }
    }

    /** ", with 2 clips, 1 device" (clips that exist only in this state), or "". */
    static std::string contents (const schema::Track& track, const StateIndex& other)
    {
        std::int64_t clips = 0;
        for (const auto& clip : track.clips)
            if (other.clip (clip.id) == nullptr)
                ++clips;
        std::vector<std::string> parts;
        if (clips > 0)
            parts.push_back (plural (clips, "clip", "clips"));
        if (!track.devices.empty())
            parts.push_back (plural (static_cast<std::int64_t> (track.devices.size()), "device", "devices"));
        if (!track.sends.empty())
            parts.push_back (plural (static_cast<std::int64_t> (track.sends.size()), "send", "sends"));
        if (!track.automation.empty())
            parts.push_back (
                plural (static_cast<std::int64_t> (track.automation.size()), "automation lane", "automation lanes"));
        std::string text;
        for (std::size_t i = 0; i < parts.size(); ++i)
            text += (i == 0 ? "" : ", ") + parts[i];
        return text;
    }

    static std::string kindName (schema::TrackKind kind)
    {
        switch (kind)
        {
        case schema::TrackKind::midi:
            return "MIDI";
        case schema::TrackKind::audio:
            return "audio";
        case schema::TrackKind::return_:
            return "return";
        case schema::TrackKind::group:
            return "group";
        }
        return "";
    }

    /** `group "Drums"`. */
    static std::string groupLabel (const StateIndex& state, const std::string& groupId)
    {
        return "group " + quoted (state.trackName (groupId));
    }

    void removedTracks()
    {
        for (const auto& track : from.state.project.tracks)
        {
            if (to.track (track.id) != nullptr)
                continue;
            const Channel channel{track.id, track.name, false};
            const auto had = contents (track, to);
            add (change (Kind::trackRemoved, &channel,
                         "Track " + quoted (track.name) + " (" + kindName (track.kind) + ") removed" +
                             (track.parentId ? " from " + groupLabel (from, *track.parentId) : "") +
                             (had.empty() ? "" : " (it had " + had + ")")));
        }
    }

    void trackChanges (const schema::Track& track, std::size_t index, const std::set<std::string>& moved)
    {
        const Channel channel{track.id, track.name, false};
        const auto* old = from.track (track.id);
        if (old == nullptr)
        {
            const auto has = contents (track, from);
            add (change (Kind::trackAdded, &channel,
                         "Track " + quoted (track.name) + " (" + kindName (track.kind) + ") added" +
                             (track.parentId ? " to " + groupLabel (to, *track.parentId) : "") +
                             (has.empty() ? "" : " with " + has)));
            clipChanges (track, nullptr, channel);
            return;
        }

        if (old->name != track.name)
        {
            auto item = change (Kind::trackRenamed, &channel,
                                "Track " + quoted (old->name) + " renamed to " + quoted (track.name));
            item.fromText = old->name;
            item.toText = track.name;
            add (std::move (item));
        }
        if (old->parentId != track.parentId)
        {
            const auto where = !track.parentId  ? "out of " + groupLabel (from, *old->parentId)
                               : !old->parentId ? "into " + groupLabel (to, *track.parentId)
                                                : "from " + groupLabel (from, *old->parentId) + " to " +
                                                      groupLabel (to, *track.parentId);
            auto item = change (Kind::trackRegrouped, &channel, channel.capitalLabel() + " moved " + where);
            item.from = static_cast<double> (from.trackIndex.at (track.id));
            item.to = static_cast<double> (index);
            item.fromText = old->parentId;
            item.toText = track.parentId;
            add (std::move (item));
        }
        if (moved.count (track.id) > 0)
        {
            const auto oldIndex = from.trackIndex.at (track.id);
            auto item = change (Kind::trackMoved, &channel,
                                channel.capitalLabel() + " moved from index " + std::to_string (oldIndex) +
                                    " to index " + std::to_string (index));
            item.from = static_cast<double> (oldIndex);
            item.to = static_cast<double> (index);
            add (std::move (item));
        }

        if (old->color != track.color)
        {
            auto item = change (Kind::trackColor, &channel,
                                channel.capitalLabel() + " color changed from " + old->color.value_or ("default") +
                                    " to " + track.color.value_or ("default"));
            item.fromText = old->color;
            item.toText = track.color;
            add (std::move (item));
        }

        mixerChanges (channel, old->volumeDb, track.volumeDb, old->pan, track.pan);
        if (old->muted != track.muted)
            mixerFlag (channel, "muted", old->muted, track.muted, track.muted ? "muted" : "unmuted");
        if (old->soloed != track.soloed)
            mixerFlag (channel, "soloed", old->soloed, track.soloed, track.soloed ? "soloed" : "unsoloed");

        sendChanges (*old, track, channel);
        clipChanges (track, old, channel);
        deviceChanges (old->devices, track.devices, channel);
        automationChanges (old->automation, track.automation, channel);
    }

    void mixerChanges (const Channel& channel, double oldVolume, double volume, double oldPan, double pan)
    {
        if (differs (oldVolume, volume))
        {
            auto item = change (Kind::mixer, &channel,
                                channel.capitalLabel() + " volume changed from " + number (oldVolume) + " to " +
                                    number (volume) + " dB");
            item.property = "volumeDb";
            item.from = oldVolume;
            item.to = volume;
            add (std::move (item));
        }
        if (differs (oldPan, pan))
        {
            auto item =
                change (Kind::mixer, &channel,
                        channel.capitalLabel() + " pan changed from " + number (oldPan) + " to " + number (pan));
            item.property = "pan";
            item.from = oldPan;
            item.to = pan;
            add (std::move (item));
        }
    }

    void mixerFlag (const Channel& channel, const char* property, bool oldValue, bool value, const char* verb)
    {
        auto item = change (Kind::mixer, &channel, channel.capitalLabel() + " " + verb);
        item.property = property;
        item.from = flag (oldValue);
        item.to = flag (value);
        add (std::move (item));
    }

    void sendChanges (const schema::Track& old, const schema::Track& track, const Channel& channel)
    {
        const auto findSend = [] (const std::vector<schema::Send>& sends, const std::string& returnId)
        {
            const auto it = std::find_if (sends.begin(), sends.end(),
                                          [&] (const schema::Send& send) { return send.returnTrackId == returnId; });
            return it == sends.end() ? nullptr : &*it;
        };
        const auto withSend = [] (schema::VersionChange item, const std::string& returnId)
        {
            item.returnTrackId = returnId;
            return item;
        };
        const auto position = [] (bool preFader) { return preFader ? "pre-fader" : "post-fader"; };

        for (const auto& send : old.sends)
            if (findSend (track.sends, send.returnTrackId) == nullptr)
                add (withSend (change (Kind::sendRemoved, &channel,
                                       "Send from " + channel.label() + " to return " +
                                           quoted (from.trackName (send.returnTrackId)) + " removed"),
                               send.returnTrackId));

        for (const auto& send : track.sends)
        {
            const auto label =
                "Send from " + channel.label() + " to return " + quoted (to.trackName (send.returnTrackId));
            const auto* before = findSend (old.sends, send.returnTrackId);
            if (before == nullptr)
            {
                auto item = withSend (
                    change (Kind::sendAdded, &channel,
                            label + " added at " + number (send.levelDb) + " dB (" + position (send.preFader) + ")"),
                    send.returnTrackId);
                item.to = send.levelDb;
                add (std::move (item));
                continue;
            }
            if (differs (before->levelDb, send.levelDb))
            {
                auto item = withSend (change (Kind::sendChanged, &channel,
                                              label + " level changed from " + number (before->levelDb) + " to " +
                                                  number (send.levelDb) + " dB"),
                                      send.returnTrackId);
                item.property = "levelDb";
                item.from = before->levelDb;
                item.to = send.levelDb;
                add (std::move (item));
            }
            if (before->preFader != send.preFader)
            {
                auto item = withSend (
                    change (Kind::sendChanged, &channel, label + " is now " + std::string (position (send.preFader))),
                    send.returnTrackId);
                item.property = "preFader";
                item.from = flag (before->preFader);
                item.to = flag (send.preFader);
                add (std::move (item));
            }
        }
    }

    static schema::VersionChange withClip (schema::VersionChange item, const schema::Clip& clip)
    {
        item.clipId = clip.id;
        item.name = clip.name;
        return item;
    }

    /** The clips of `track` (in `to`); `old` is the same track in `from` (nullptr if the track was added). */
    void clipChanges (const schema::Track& track, const schema::Track* old, const Channel& channel)
    {
        if (old != nullptr)
            for (const auto& clip : old->clips)
                if (to.clip (clip.id) == nullptr)
                    add (withClip (change (Kind::clipRemoved, &channel,
                                           "Clip " + quoted (clip.name) + " removed from " + channel.label() +
                                               " (was at beat " + number (clip.start) + ")"),
                                   clip));

        for (const auto& clip : track.clips)
        {
            const auto* before = from.clip (clip.id);
            if (before == nullptr)
            {
                if (old == nullptr)
                    continue; // counted by trackAdded
                auto text = "Clip " + quoted (clip.name) + " added on " + channel.label() + " at beat " +
                            number (clip.start) + ", " + number (clip.length) + " beats long";
                if (clip.noteCount)
                    text += ", " + plural (*clip.noteCount, "note", "notes");
                auto item = withClip (change (Kind::clipAdded, &channel, std::move (text)), clip);
                item.to = clip.start;
                add (std::move (item));
                continue;
            }
            singleClipChanges (*before, clip, channel);
        }
    }

    /** T-119: "off" or "beats 0 to 4" (content beats; the place where the clip starts is added if it is not 0). */
    static std::string loopText (const schema::Clip& clip)
    {
        if (!clip.loop)
            return "off";
        auto text = "beats " + number (clip.loop->start) + " to " + number (clip.loop->start + clip.loop->length);
        if (clip.loop->offset > 0.0)
            text += " (clip starts " + number (clip.loop->offset) + " beats into it)";
        return text;
    }

    /** T-132: "off" or "on (source tempo 120 BPM)". */
    static std::string warpText (const schema::Clip& clip)
    {
        return clip.warp ? "on (source tempo " + number (clip.warp->sourceBpm) + " BPM)" : "off";
    }

    /** T-133: "the file's own" or e.g. "+7 semitones -12.5 cents". */
    static std::string pitchText (const schema::Clip& clip)
    {
        if (!clip.pitch)
            return "the file's own";
        const auto withSign = [] (double value) { return (value > 0.0 ? "+" : "") + number (value); };
        auto text = withSign (static_cast<double> (clip.pitch->semitones)) + " semitones";
        if (!juce::exactlyEqual (clip.pitch->cents, 0.0))
            text += " " + withSign (clip.pitch->cents) + " cents";
        return text;
    }

    void singleClipChanges (const schema::Clip& before, const schema::Clip& clip, const Channel& channel)
    {
        const auto label = "Clip " + quoted (clip.name);
        const bool otherTrack = before.trackId != clip.trackId;
        if (otherTrack || differs (before.start, clip.start))
        {
            auto text = label + " moved";
            if (otherTrack)
                text += " from track " + quoted (from.trackName (before.trackId)) + " to " + channel.label();
            else
                text += " on " + channel.label();
            if (differs (before.start, clip.start))
                text += " from beat " + number (before.start) + " to beat " + number (clip.start);
            else
                text += " (still at beat " + number (clip.start) + ")";
            auto item = withClip (change (Kind::clipMoved, &channel, std::move (text)), clip);
            item.from = before.start;
            item.to = clip.start;
            if (otherTrack)
            {
                item.fromText = before.trackId;
                item.toText = clip.trackId;
            }
            add (std::move (item));
        }

        const auto where = label + " on " + channel.label() + ": ";
        const auto numberChange = [&] (const char* property, const char* what, const std::optional<double>& a,
                                       const std::optional<double>& b, const char* unit)
        {
            if (!differs (a, b))
                return;
            auto item = withClip (change (Kind::clipChanged, &channel,
                                          where + what + " changed from " + (a ? number (*a) : "none") + " to " +
                                              (b ? number (*b) : "none") + unit),
                                  clip);
            item.property = property;
            item.from = a;
            item.to = b;
            add (std::move (item));
        };
        const auto textChange = [&] (const char* property, const std::string& description,
                                     const std::optional<std::string>& a, const std::optional<std::string>& b)
        {
            if (a == b)
                return;
            auto item = withClip (change (Kind::clipChanged, &channel, where + description), clip);
            item.property = property;
            item.fromText = a;
            item.toText = b;
            add (std::move (item));
        };

        numberChange ("length", "length", before.length, clip.length, " beats");
        if (before.name != clip.name)
            textChange ("name", "renamed from " + quoted (before.name), before.name, clip.name);
        textChange ("color", "color changed from " + before.color + " to " + clip.color, before.color, clip.color);
        if (before.muted != clip.muted)
        {
            auto item =
                withClip (change (Kind::clipChanged, &channel, where + (clip.muted ? "muted" : "unmuted")), clip);
            item.property = "muted";
            item.from = flag (before.muted);
            item.to = flag (clip.muted);
            add (std::move (item));
        }
        numberChange ("gainDb", "gain", before.gainDb, clip.gainDb, " dB");
        numberChange ("fadeIn", "fade-in", before.fadeIn, clip.fadeIn, " beats");
        numberChange ("fadeOut", "fade-out", before.fadeOut, clip.fadeOut, " beats");
        numberChange ("offset", "offset", before.offset, clip.offset, " beats");
        textChange ("audioFile", "audio file changed", before.audioFile, clip.audioFile);
        if (const auto a = loopText (before), b = loopText (clip); a != b)
            textChange ("loop", "loop changed from " + a + " to " + b, a, b);
        if (const auto a = warpText (before), b = warpText (clip); a != b)
            textChange ("warp", "warp changed from " + a + " to " + b, a, b);
        if (const auto a = pitchText (before), b = pitchText (clip); a != b)
            textChange ("pitch", "pitch changed from " + a + " to " + b, a, b);

        if (before.noteCount != clip.noteCount || before.notesHash != clip.notesHash)
        {
            const auto a = before.noteCount.value_or (0);
            const auto b = clip.noteCount.value_or (0);
            auto text = "Notes changed in clip " + quoted (clip.name) + " on " + channel.label() + ": ";
            text += a == b ? plural (b, "note", "notes") + ", edited"
                           : "from " + std::to_string (a) + " to " + plural (b, "note", "notes");
            auto item = withClip (change (Kind::clipNotes, &channel, std::move (text)), clip);
            item.property = "noteCount";
            item.from = static_cast<double> (a);
            item.to = static_cast<double> (b);
            add (std::move (item));
        }
    }

    static schema::VersionChange withDevice (schema::VersionChange item, const schema::Device& device)
    {
        item.deviceId = device.id;
        item.name = device.name;
        return item;
    }

    void deviceChanges (const std::vector<schema::Device>& oldDevices, const std::vector<schema::Device>& devices,
                        const Channel& channel)
    {
        const auto findIn = [] (const std::vector<schema::Device>& list, const std::string& id) -> const schema::Device*
        {
            const auto it =
                std::find_if (list.begin(), list.end(), [&] (const schema::Device& device) { return device.id == id; });
            return it == list.end() ? nullptr : &*it;
        };

        for (std::size_t i = 0; i < oldDevices.size(); ++i)
            if (findIn (devices, oldDevices[i].id) == nullptr)
            {
                auto item = withDevice (change (Kind::deviceRemoved, &channel,
                                                "Device " + quoted (oldDevices[i].name) + " (" +
                                                    oldDevices[i].pluginId + ") removed from " + channel.label()),
                                        oldDevices[i]);
                item.from = static_cast<double> (i);
                item.fromText = oldDevices[i].pluginId;
                add (std::move (item));
            }

        std::vector<std::string> commonFrom;
        std::vector<std::string> commonTo;
        for (const auto& device : oldDevices)
            if (findIn (devices, device.id) != nullptr)
                commonFrom.push_back (device.id);
        for (const auto& device : devices)
            if (findIn (oldDevices, device.id) != nullptr)
                commonTo.push_back (device.id);
        const auto moved = movedIds (commonFrom, commonTo);

        for (std::size_t i = 0; i < devices.size(); ++i)
        {
            const auto& device = devices[i];
            const auto label = "Device " + quoted (device.name);
            const auto* before = findIn (oldDevices, device.id);
            if (before == nullptr)
            {
                auto item = withDevice (change (Kind::deviceAdded, &channel,
                                                label + " (" + device.pluginId + ") added to " + channel.label() +
                                                    " at index " + std::to_string (i)),
                                        device);
                item.to = static_cast<double> (i);
                item.toText = device.pluginId;
                add (std::move (item));
                continue;
            }
            if (moved.count (device.id) > 0)
            {
                const auto oldIndex = static_cast<std::size_t> (std::find_if (oldDevices.begin(), oldDevices.end(),
                                                                              [&] (const schema::Device& d)
                                                                              { return d.id == device.id; }) -
                                                                oldDevices.begin());
                auto item = withDevice (change (Kind::deviceMoved, &channel,
                                                label + " on " + channel.label() + " moved from index " +
                                                    std::to_string (oldIndex) + " to index " + std::to_string (i)),
                                        device);
                item.from = static_cast<double> (oldIndex);
                item.to = static_cast<double> (i);
                add (std::move (item));
            }
            if (before->bypassed != device.bypassed)
            {
                auto item = withDevice (
                    change (Kind::deviceBypass, &channel,
                            label + " on " + channel.label() + (device.bypassed ? " bypassed" : " no longer bypassed")),
                    device);
                item.property = "bypassed";
                item.from = flag (before->bypassed);
                item.to = flag (device.bypassed);
                add (std::move (item));
            }
            if (before->sidechainSourceTrackId != device.sidechainSourceTrackId)
            {
                const auto& source = device.sidechainSourceTrackId;
                auto item =
                    withDevice (change (Kind::deviceSidechain, &channel,
                                        label + " on " + channel.label() +
                                            (source ? " listens to " + quoted (to.trackName (*source)) + " (sidechain)"
                                                    : " has no sidechain source any more")),
                                device);
                item.fromText = before->sidechainSourceTrackId;
                item.toText = source;
                add (std::move (item));
            }
            parameterChanges (device, channel);
            samplerChanges (device, channel);
        }
    }

    void parameterChanges (const schema::Device& device, const Channel& channel)
    {
        const auto* oldParameters = from.parameters (device.id);
        const auto* parameters = to.parameters (device.id);
        if (oldParameters == nullptr || parameters == nullptr)
            return;

        for (const auto& parameter : *parameters)
        {
            const auto it =
                std::find_if (oldParameters->begin(), oldParameters->end(),
                              [&] (const schema::DeviceParameter& candidate) { return candidate.id == parameter.id; });
            if (it == oldParameters->end() || !differs (it->normalized, parameter.normalized))
                continue;
            const auto& before = *it;

            const auto shown = [] (const schema::DeviceParameter& p)
            {
                if (!p.text.empty())
                    return p.text;
                return p.value_ ? number (*p.value_) : number (p.normalized);
            };
            schema::VersionChange item =
                change (Kind::deviceParameter, &channel,
                        "Device " + quoted (device.name) + " on " + channel.label() + ": " + parameter.name +
                            " changed from " + shown (before) + " to " + shown (parameter));
            item.deviceId = device.id;
            item.parameterId = parameter.id;
            item.name = parameter.name;
            const bool plain = before.value_.has_value() && parameter.value_.has_value();
            item.property = plain ? "value" : "normalized";
            item.from = plain ? *before.value_ : before.normalized;
            item.to = plain ? *parameter.value_ : parameter.normalized;
            item.fromText = before.text;
            item.toText = parameter.text;
            add (std::move (item));
        }
    }

    void samplerChanges (const schema::Device& device, const Channel& channel)
    {
        if (from.state.samplerSounds.count (device.id) == 0 || to.state.samplerSounds.count (device.id) == 0)
            return;
        const auto& oldSounds = from.state.samplerSounds.at (device.id);
        const auto& sounds = to.state.samplerSounds.at (device.id);
        const auto findIn = [] (const std::vector<schema::SamplerSound>& list, const std::string& id)
        {
            const auto it = std::find_if (list.begin(), list.end(),
                                          [&] (const schema::SamplerSound& sound) { return sound.id == id; });
            return it == list.end() ? nullptr : &*it;
        };
        const auto where = " in device " + quoted (device.name) + " on " + channel.label();
        const auto soundChange = [&] (Kind kind, const schema::SamplerSound& sound, const std::string& text)
        {
            auto item = change (kind, &channel, "Sample " + quoted (sound.name) + where + text);
            item.deviceId = device.id;
            item.soundId = sound.id;
            item.name = sound.name;
            return item;
        };

        for (const auto& old : oldSounds)
            if (findIn (sounds, old.id) == nullptr)
                add (soundChange (Kind::samplerSoundRemoved, old, " removed"));
        for (const auto& sound : sounds)
        {
            const auto* old = findIn (oldSounds, sound.id);
            if (old == nullptr)
            {
                add (soundChange (Kind::samplerSoundAdded, sound, " added"));
                continue;
            }
            const auto numberChange = [&] (const char* property, double before, double after)
            {
                if (!differs (before, after))
                    return;
                auto item = soundChange (Kind::samplerSoundChanged, sound,
                                         std::string (": ") + property + " changed from " + number (before) + " to " +
                                             number (after));
                item.property = property;
                item.from = before;
                item.to = after;
                add (std::move (item));
            };
            if (old->audioFile != sound.audioFile)
            {
                auto item = soundChange (Kind::samplerSoundChanged, sound, ": audio file replaced");
                item.property = "audioFile";
                item.fromText = old->audioFile;
                item.toText = sound.audioFile;
                add (std::move (item));
            }
            if (old->name != sound.name)
            {
                auto item = soundChange (Kind::samplerSoundChanged, sound, ": renamed from " + quoted (old->name));
                item.property = "name";
                item.fromText = old->name;
                item.toText = sound.name;
                add (std::move (item));
            }
            numberChange ("rootNote", static_cast<double> (old->rootNote), static_cast<double> (sound.rootNote));
            numberChange ("lowNote", static_cast<double> (old->lowNote), static_cast<double> (sound.lowNote));
            numberChange ("highNote", static_cast<double> (old->highNote), static_cast<double> (sound.highNote));
            numberChange ("gainDb", old->gainDb, sound.gainDb);
            numberChange ("pan", old->pan, sound.pan);
            numberChange ("startSeconds", old->startSeconds, sound.startSeconds);
            if (differs (old->endSeconds, sound.endSeconds))
            {
                const auto shown = [] (const std::optional<double>& end)
                { return end ? number (*end) : std::string ("the end of the file"); };
                auto item = soundChange (Kind::samplerSoundChanged, sound,
                                         ": endSeconds changed from " + shown (old->endSeconds) + " to " +
                                             shown (sound.endSeconds));
                item.property = "endSeconds";
                item.from = old->endSeconds;
                item.to = sound.endSeconds;
                add (std::move (item));
            }
            numberChange ("chokeGroup", static_cast<double> (old->chokeGroup), static_cast<double> (sound.chokeGroup));
        }
    }

    /** A readable name of an automation target: "volume", "pan", "send to "Reverb"", "Synth: Level". */
    std::string targetLabel (const std::string& target) const
    {
        if (target.rfind ("send:", 0) == 0)
            return "send to " + quoted (to.track (target.substr (5)) != nullptr ? to.trackName (target.substr (5))
                                                                                : from.trackName (target.substr (5)));
        if (target.rfind ("device:", 0) == 0)
        {
            const auto rest = target.substr (7);
            const auto colon = rest.find (':');
            if (colon != std::string::npos)
            {
                const auto deviceId = rest.substr (0, colon);
                const auto parameterId = rest.substr (colon + 1);
                for (const auto* index : {&to, &from})
                    if (const auto* list = index->parameters (deviceId))
                        for (const auto& parameter : *list)
                            if (parameter.id == parameterId)
                            {
                                const auto name = index->deviceNames.find (deviceId);
                                return (name == index->deviceNames.end() ? deviceId : quoted (name->second)) + ": " +
                                       parameter.name;
                            }
            }
        }
        return target;
    }

    schema::VersionChange automationChange (Kind kind, const Channel& channel, const std::string& target,
                                            std::string description) const
    {
        auto item = change (kind, &channel, std::move (description));
        item.target = target;
        if (target.rfind ("device:", 0) == 0)
        {
            const auto rest = target.substr (7);
            const auto colon = rest.find (':');
            if (colon != std::string::npos)
            {
                item.deviceId = rest.substr (0, colon);
                item.parameterId = rest.substr (colon + 1);
            }
        }
        else if (target.rfind ("send:", 0) == 0)
            item.returnTrackId = target.substr (5);
        return item;
    }

    void automationChanges (const std::vector<schema::AutomationSummary>& oldLanes,
                            const std::vector<schema::AutomationSummary>& lanes, const Channel& channel)
    {
        const auto findIn = [] (const std::vector<schema::AutomationSummary>& list, const std::string& target)
        {
            const auto it = std::find_if (list.begin(), list.end(), [&] (const schema::AutomationSummary& lane)
                                          { return lane.target == target; });
            return it == list.end() ? nullptr : &*it;
        };

        for (const auto& lane : oldLanes)
            if (findIn (lanes, lane.target) == nullptr)
            {
                auto item =
                    automationChange (Kind::automationRemoved, channel, lane.target,
                                      "Automation of " + targetLabel (lane.target) + " on " + channel.label() +
                                          " removed (it had " + plural (lane.pointCount, "point", "points") + ")");
                item.from = static_cast<double> (lane.pointCount);
                add (std::move (item));
            }

        for (const auto& lane : lanes)
        {
            const auto label = "Automation of " + targetLabel (lane.target) + " on " + channel.label();
            const auto* before = findIn (oldLanes, lane.target);
            if (before == nullptr)
            {
                auto item = automationChange (Kind::automationAdded, channel, lane.target,
                                              label + " added (" + plural (lane.pointCount, "point", "points") + ")");
                item.to = static_cast<double> (lane.pointCount);
                add (std::move (item));
                continue;
            }
            if (before->pointsHash != lane.pointsHash || before->pointCount != lane.pointCount)
            {
                auto item = automationChange (Kind::automationChanged, channel, lane.target,
                                              label + " changed (" + std::to_string (before->pointCount) + " to " +
                                                  plural (lane.pointCount, "point", "points") + ")");
                item.property = "points";
                item.from = static_cast<double> (before->pointCount);
                item.to = static_cast<double> (lane.pointCount);
                add (std::move (item));
            }
            if (before->enabled != lane.enabled)
            {
                auto item = automationChange (Kind::automationChanged, channel, lane.target,
                                              label + (lane.enabled ? " switched on" : " switched off"));
                item.property = "enabled";
                item.from = flag (before->enabled);
                item.to = flag (lane.enabled);
                add (std::move (item));
            }
        }
    }

    void masterChanges()
    {
        const auto& old = from.state.project.master;
        const auto& master = to.state.project.master;
        const Channel channel{std::string (model::masterId), "Master", true};
        mixerChanges (channel, old.volumeDb, master.volumeDb, old.pan, master.pan);
        deviceChanges (old.devices, master.devices, channel);
        automationChanges (old.automation, master.automation, channel);
    }

    StateIndex from;
    StateIndex to;
    std::vector<schema::VersionChange> changes;
};

std::string summaryOf (const std::vector<schema::VersionChange>& changes)
{
    if (changes.empty())
        return "No changes";

    std::map<std::string, std::int64_t> counts;
    std::optional<std::string> tempo;
    std::optional<std::string> timeSignature;
    for (const auto& item : changes)
    {
        switch (item.kind)
        {
        case Kind::tempo:
            tempo = "tempo " + number (item.from.value_or (0.0)) + " to " + number (item.to.value_or (0.0)) + " BPM";
            break;
        case Kind::timeSignature:
            timeSignature = "time signature " + item.fromText.value_or ("") + " to " + item.toText.value_or ("");
            break;
        case Kind::mixer:
            ++counts["mixer:" + item.property.value_or ("")];
            break;
        default:
            ++counts[std::string (schema::toString (item.kind))];
            break;
        }
    }

    std::vector<std::string> parts;
    if (tempo)
        parts.push_back (*tempo);
    if (timeSignature)
        parts.push_back (*timeSignature);
    const auto count = [&] (const std::string& key) { return counts.count (key) > 0 ? counts.at (key) : 0; };
    if (count ("loop") > 0)
        parts.emplace_back ("loop changed");

    struct Phrase
    {
        const char* key;
        const char* singular;
        const char* pluralForm;
    };
    static const Phrase phrases[] = {
        {"keyAdded", "key added", "keys added"},
        {"keyRemoved", "key removed", "keys removed"},
        {"keyChanged", "key change", "key changes"},
        {"trackAdded", "track added", "tracks added"},
        {"trackRemoved", "track removed", "tracks removed"},
        {"trackRenamed", "track renamed", "tracks renamed"},
        {"trackMoved", "track moved", "tracks moved"},
        {"trackColor", "track color change", "track color changes"},
        {"trackRegrouped", "track regrouped", "tracks regrouped"},
        {"mixer:volumeDb", "volume change", "volume changes"},
        {"mixer:pan", "pan change", "pan changes"},
        {"mixer:muted", "mute change", "mute changes"},
        {"mixer:soloed", "solo change", "solo changes"},
        {"sendAdded", "send added", "sends added"},
        {"sendRemoved", "send removed", "sends removed"},
        {"sendChanged", "send change", "send changes"},
        {"clipAdded", "clip added", "clips added"},
        {"clipRemoved", "clip removed", "clips removed"},
        {"clipMoved", "clip moved", "clips moved"},
        {"clipChanged", "clip change", "clip changes"},
        {"clipNotes", "clip with changed notes", "clips with changed notes"},
        {"deviceAdded", "device added", "devices added"},
        {"deviceRemoved", "device removed", "devices removed"},
        {"deviceMoved", "device moved", "devices moved"},
        {"deviceBypass", "bypass change", "bypass changes"},
        {"deviceSidechain", "sidechain change", "sidechain changes"},
        {"deviceParameter", "parameter change", "parameter changes"},
        {"samplerSoundAdded", "sample added to a sampler", "samples added to samplers"},
        {"samplerSoundRemoved", "sample removed from a sampler", "samples removed from samplers"},
        {"samplerSoundChanged", "sampler sample change", "sampler sample changes"},
        {"automationAdded", "automation lane added", "automation lanes added"},
        {"automationRemoved", "automation lane removed", "automation lanes removed"},
        {"automationChanged", "automation change", "automation changes"},
    };
    for (const auto& phrase : phrases)
        if (const auto n = count (phrase.key); n > 0)
            parts.push_back (plural (n, phrase.singular, phrase.pluralForm));

    std::string text;
    for (std::size_t i = 0; i < parts.size(); ++i)
        text += (i == 0 ? "" : ", ") + parts[i];
    if (!text.empty() && text[0] >= 'a' && text[0] <= 'z')
        text[0] = static_cast<char> (text[0] - 'a' + 'A');
    return text + ".";
}
} // namespace

DiffState diffStateOf (model::Project& project)
{
    JUCE_ASSERT_MESSAGE_THREAD;

    DiffState state;
    state.project = project.snapshot();
    // The fields that describe the file, not the state.
    state.project.dirty = false;
    state.project.name.reset();
    state.project.path.reset();
    state.project.audioFolder.reset();
    state.project.ab.reset();

    const auto collect = [&] (const std::vector<schema::Device>& devices)
    {
        for (const auto& device : devices)
            if (const auto location = model::findDevice (project.edit(), device.id); location && location->plugin)
            {
                state.parameters.emplace (device.id, model::deviceParameters (*location->plugin));
                if (auto* sampler = model::asSampler (*location->plugin))
                    state.samplerSounds.emplace (device.id, model::samplerSounds (*sampler));
            }
    };
    for (const auto& track : state.project.tracks)
        collect (track.devices);
    collect (state.project.master.devices);
    return state;
}

DiffResult diffStates (const DiffState& from, const DiffState& to, std::size_t maxChanges)
{
    auto changes = Differ (from, to).run();

    DiffResult result;
    result.changeCount = static_cast<std::int64_t> (changes.size());
    result.summary = summaryOf (changes);
    if (changes.size() > maxChanges)
    {
        changes.resize (maxChanges);
        result.truncated = true;
    }
    result.changes = std::move (changes);
    return result;
}
} // namespace vibe::versioning
