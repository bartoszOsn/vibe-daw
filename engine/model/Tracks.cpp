#include "vibe/model/Tracks.h"

#include "vibe/audio/TrackFader.h"
#include "vibe/model/Automation.h"
#include "vibe/model/Clips.h"
#include "vibe/model/Devices.h"
#include "vibe/model/Mixer.h"
#include "vibe/model/Sends.h"
#include "vibe/model/TrackInputs.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace vibe::model
{
namespace
{
constexpr std::string_view midiKindValue = "midi";
constexpr std::string_view audioKindValue = "audio";
constexpr std::string_view returnKindValue = "return";

std::string_view kindValue (schema::TrackKind kind)
{
    switch (kind)
    {
    case schema::TrackKind::midi:
        return midiKindValue;
    case schema::TrackKind::return_:
        return returnKindValue;
    case schema::TrackKind::audio:
        break;
    }
    return audioKindValue;
}

/** Rounds `value` to 1 / `scale` (mixer values are reported with a few decimals, not float noise). */
double roundTo (float value, double scale)
{
    return std::round (static_cast<double> (value) * scale) / scale + 0.0; // + 0.0: no -0
}
} // namespace

const juce::Identifier& trackKindProperty()
{
    static const juce::Identifier property{"vibeKind"};
    return property;
}

juce::Array<tracktion::AudioTrack*> arrangementTracks (tracktion::Edit& edit)
{
    return tracktion::getAudioTracks (edit);
}

tracktion::AudioTrack* findTrack (tracktion::Edit& edit, std::string_view trackId)
{
    const auto wanted = juce::String::fromUTF8 (trackId.data(), static_cast<int> (trackId.size()));
    if (wanted.isEmpty())
        return nullptr;

    for (auto* track : arrangementTracks (edit))
        if (track->itemID.toString() == wanted)
            return track;

    return nullptr;
}

schema::TrackKind trackKind (const tracktion::AudioTrack& track)
{
    const auto value = track.state.getProperty (trackKindProperty()).toString();
    if (value == juce::String (midiKindValue.data()))
        return schema::TrackKind::midi;
    if (value == juce::String (returnKindValue.data()))
        return schema::TrackKind::return_;
    return schema::TrackKind::audio;
}

schema::Track toSchemaTrack (const tracktion::AudioTrack& track)
{
    schema::Track result;
    result.id = track.itemID.toString().toStdString();
    result.name = track.getName().toStdString();
    result.kind = trackKind (track);
    auto& mutableTrack = const_cast<tracktion::AudioTrack&> (track); // Tracktion's accessors are not const
    result.clips = clipList (mutableTrack);
    result.devices = deviceList (mutableTrack);
    result.volumeDb = roundTo (trackVolumeDb (mutableTrack), 1.0e4);
    result.pan = roundTo (trackPan (mutableTrack), 1.0e4);
    result.muted = isTrackMuted (track);
    result.soloed = isTrackSoloed (track);
    // T-071: input, monitoring and arm (a return track has none of them)
    if (result.kind != schema::TrackKind::return_)
    {
        result.input = toSchemaTrackInput (track);
        result.monitor = trackMonitor (track);
        result.armed = isTrackArmed (track);
    }
    else
    {
        result.monitor = schema::TrackMonitor::auto_;
        result.armed = false;
    }
    result.sends = sendList (mutableTrack);
    result.automation = automationSummary (mutableTrack.edit, &mutableTrack);
    return result;
}

std::vector<schema::Track> trackList (tracktion::Edit& edit)
{
    std::vector<schema::Track> result;
    for (const auto* track : arrangementTracks (edit))
        result.push_back (toSchemaTrack (*track));
    return result;
}

std::optional<std::string> trackNameProblem (const juce::String& name)
{
    if (name.trim().isEmpty())
        return "must not be empty or blank";

    if (name.length() > maxTrackNameLength)
        return "must be at most " + std::to_string (maxTrackNameLength) + " characters";

    // Mirrors tracktion::AudioTrack::sanityCheckName(), which empties such names.
    if (name.startsWithIgnoreCase ("Track ") && name.substring (6).trim().containsOnly ("0123456789"))
        return "names of the form \"Track <number>\" are reserved";

    return std::nullopt;
}

int maxArrangementTracks (tracktion::Edit& edit)
{
    // Tracktion's limit counts every track of the Edit, including the global ones (master, tempo, marker,
    // chord, arranger) that are not arrangement tracks.
    const auto limit = edit.engine.getEngineBehaviour().getEditLimits().maxNumTracks;
    const auto globalTracks = tracktion::getAllTracks (edit).size() - arrangementTracks (edit).size();
    return std::max (0, limit - globalTracks);
}

juce::String defaultTrackName (tracktion::Edit& edit, schema::TrackKind kind)
{
    const juce::String prefix = kind == schema::TrackKind::midi      ? "MIDI "
                                : kind == schema::TrackKind::return_ ? "Return "
                                                                     : "Audio ";

    juce::StringArray used;
    for (const auto* track : arrangementTracks (edit))
        used.add (track->getName());

    for (int n = 1;; ++n)
        if (const auto candidate = prefix + juce::String (n); !used.contains (candidate))
            return candidate;
}

tracktion::AudioTrack::Ptr insertTrack (tracktion::Edit& edit, schema::TrackKind kind, const juce::String& name,
                                        int index)
{
    const auto tracks = arrangementTracks (edit);
    jassert (index >= 0 && index <= tracks.size());

    // Build the complete track state first, so inserting it is a single undoable action.
    juce::ValueTree state (tracktion::IDs::TRACK);
    state.setProperty (tracktion::IDs::name, name, nullptr);
    state.setProperty (trackKindProperty(), juce::String (kindValue (kind).data()), nullptr);
    if (kind == schema::TrackKind::return_)
    {
        // T-048: a return track plays its aux bus (first plugin) and is solo-safe; see Sends.h.
        state.appendChild (createReturnPluginState (unusedReturnBusNumber (edit)), nullptr);
        state.setProperty (tracktion::IDs::soloIsolate, true, nullptr);
    }
    // T-047: every new track has its fader (volume/pan) as the last plugin; see Mixer.h.
    state.appendChild (audio::TrackFaderPlugin::create(), nullptr);

    // All arrangement tracks are children of the Edit state (no folder tracks yet). Tracktion keeps them
    // after every other child (tracktion::TrackList::sortTracksByType, run asynchronously after a track is
    // added), so insert there: before the track now at `index`, or after the last child of the Edit.
    juce::ValueTree preceding;
    if (index > 0)
        preceding = tracks[index - 1]->state;
    else if (!tracks.isEmpty())
        preceding = tracks.getFirst()->state.getSibling (-1);
    else
        preceding = edit.state.getChild (edit.state.getNumChildren() - 1);

    const auto inserted = edit.insertTrack (state, edit.state, preceding, nullptr);
    auto* audioTrack = dynamic_cast<tracktion::AudioTrack*> (inserted.get());
    if (audioTrack == nullptr)
        throw std::runtime_error ("Tracktion did not create the track (track limit reached?)");

    return audioTrack;
}

void moveTrack (tracktion::Edit& edit, tracktion::AudioTrack& track, int index)
{
    const auto tracks = arrangementTracks (edit);
    jassert (index >= 0 && index < tracks.size());

    const auto from = tracks.indexOf (&track);
    if (from < 0 || from == index)
        return;

    auto parent = track.state.getParent();
    const auto& target = tracks[index]->state;
    if (target.getParent() != parent)
        throw std::runtime_error ("Moving tracks between folders is not supported");

    // ValueTree::moveChild leaves the moved child at the target's tree index: before the target
    // when moving up, after it when moving down. Either way the track ends up at `index`.
    parent.moveChild (parent.indexOf (track.state), parent.indexOf (target), &edit.getUndoManager());
}
} // namespace vibe::model
