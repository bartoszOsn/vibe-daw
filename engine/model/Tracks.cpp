#include "vibe/model/Tracks.h"

#include "vibe/audio/TrackFader.h"
#include "vibe/model/Automation.h"
#include "vibe/model/Clips.h"
#include "vibe/model/Devices.h"
#include "vibe/model/Mixer.h"
#include "vibe/model/Sends.h"
#include "vibe/model/TrackColours.h"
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
    case schema::TrackKind::group: // a FOLDERTRACK, not a property value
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

juce::Array<tracktion::Track*> displayTracks (tracktion::Edit& edit)
{
    juce::Array<tracktion::Track*> tracks;
    edit.visitAllTracksRecursive (
        [&tracks] (tracktion::Track& track)
        {
            if (track.isAudioTrack() || track.isFolderTrack()) // not the global tracks (master, tempo, marker, ...)
                tracks.add (&track);
            return true;
        });
    return tracks;
}

juce::Array<tracktion::AudioTrack*> arrangementTracks (tracktion::Edit& edit)
{
    juce::Array<tracktion::AudioTrack*> tracks;
    for (auto* track : displayTracks (edit))
        if (auto* audioTrack = dynamic_cast<tracktion::AudioTrack*> (track))
            tracks.add (audioTrack);
    return tracks;
}

tracktion::Track* findTrack (tracktion::Edit& edit, std::string_view trackId)
{
    const auto wanted = juce::String::fromUTF8 (trackId.data(), static_cast<int> (trackId.size()));
    if (wanted.isEmpty())
        return nullptr;

    for (auto* track : displayTracks (edit))
        if (track->itemID.toString() == wanted)
            return track;

    return nullptr;
}

tracktion::AudioTrack* findAudioTrack (tracktion::Edit& edit, std::string_view trackId)
{
    return dynamic_cast<tracktion::AudioTrack*> (findTrack (edit, trackId));
}

bool isGroup (const tracktion::Track& track)
{
    return track.isFolderTrack();
}

tracktion::FolderTrack* parentGroup (const tracktion::Track& track)
{
    return track.getParentFolderTrack();
}

schema::TrackKind trackKind (const tracktion::Track& track)
{
    if (isGroup (track))
        return schema::TrackKind::group;
    const auto value = track.state.getProperty (trackKindProperty()).toString();
    if (value == juce::String (midiKindValue.data()))
        return schema::TrackKind::midi;
    if (value == juce::String (returnKindValue.data()))
        return schema::TrackKind::return_;
    return schema::TrackKind::audio;
}

schema::Track toSchemaTrack (const tracktion::Track& track)
{
    schema::Track result;
    result.id = track.itemID.toString().toStdString();
    result.name = track.getName().toStdString();
    result.kind = trackKind (track);
    result.color = trackColourString (track);
    if (const auto* group = parentGroup (track))
        result.parentId = group->itemID.toString().toStdString();
    auto& mutableTrack = const_cast<tracktion::Track&> (track);              // Tracktion's accessors are not const
    auto* audioTrack = dynamic_cast<tracktion::AudioTrack*> (&mutableTrack); // nullptr for a group
    if (audioTrack != nullptr)
        result.clips = clipList (*audioTrack);
    result.devices = deviceList (mutableTrack);
    result.volumeDb = roundTo (trackVolumeDb (mutableTrack), 1.0e4);
    result.pan = roundTo (trackPan (mutableTrack), 1.0e4);
    result.muted = isTrackMuted (track);
    result.soloed = isTrackSoloed (track);
    // T-071: input, monitoring and arm (a return track and a group have none of them)
    if (audioTrack != nullptr && result.kind != schema::TrackKind::return_)
    {
        result.input = toSchemaTrackInput (*audioTrack);
        result.monitor = trackMonitor (*audioTrack);
        result.armed = isTrackArmed (*audioTrack);
    }
    else
    {
        result.monitor = schema::TrackMonitor::auto_;
        result.armed = false;
    }
    if (audioTrack != nullptr)
        result.sends = sendList (*audioTrack);
    result.automation = automationSummary (mutableTrack.edit, &mutableTrack);
    return result;
}

std::vector<schema::Track> trackList (tracktion::Edit& edit)
{
    std::vector<schema::Track> result;
    for (const auto* track : displayTracks (edit))
        result.push_back (toSchemaTrack (*track));
    return result;
}

std::optional<std::string> trackNameProblem (const juce::String& name, schema::TrackKind kind)
{
    if (name.trim().isEmpty())
        return "must not be empty or blank";

    if (name.length() > maxTrackNameLength)
        return "must be at most " + std::to_string (maxTrackNameLength) + " characters";

    // Mirrors tracktion::AudioTrack::sanityCheckName(), which empties such names.
    const auto isNumbered = [&name] (const juce::String& prefix)
    { return name.startsWithIgnoreCase (prefix) && name.substring (6).trim().containsOnly ("0123456789"); };
    if (isNumbered ("Track "))
        return "names of the form \"Track <number>\" are reserved";

    // Likewise tracktion::FolderTrack::sanityCheckName().
    if (kind == schema::TrackKind::group && (isNumbered ("Folder ") || isNumbered ("Submix ")))
        return "names of the form \"Folder <number>\" and \"Submix <number>\" are reserved for groups";

    return std::nullopt;
}

int maxArrangementTracks (tracktion::Edit& edit)
{
    // Tracktion's limit counts every track of the Edit, including the global ones (master, tempo, marker,
    // chord, arranger) that displayTracks() leaves out.
    const auto limit = edit.engine.getEngineBehaviour().getEditLimits().maxNumTracks;
    const auto globalTracks = tracktion::getAllTracks (edit).size() - displayTracks (edit).size();
    return std::max (0, limit - globalTracks);
}

juce::String defaultTrackName (tracktion::Edit& edit, schema::TrackKind kind)
{
    const juce::String prefix = kind == schema::TrackKind::midi      ? "MIDI "
                                : kind == schema::TrackKind::return_ ? "Return "
                                : kind == schema::TrackKind::group   ? "Group "
                                                                     : "Audio ";

    juce::StringArray used;
    for (const auto* track : displayTracks (edit))
        used.add (track->getName());

    for (int n = 1;; ++n)
        if (const auto candidate = prefix + juce::String (n); !used.contains (candidate))
            return candidate;
}

tracktion::FolderTrack* groupAt (tracktion::Edit& edit, int index)
{
    const auto tracks = displayTracks (edit);
    return index >= 0 && index < tracks.size() ? parentGroup (*tracks[index]) : nullptr;
}

tracktion::AudioTrack::Ptr insertTrack (tracktion::Edit& edit, schema::TrackKind kind, const juce::String& name,
                                        int index)
{
    const auto tracks = displayTracks (edit);
    jassert (index >= 0 && index <= tracks.size());
    jassert (kind != schema::TrackKind::group); // groupTracks()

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

    // A track is a child of the Edit state or of its group's state. Tracktion keeps the Edit's tracks after every
    // other child (tracktion::TrackList::sortTracksByType, run asynchronously after a track is added), so insert
    // there: before the track now at `index` (in its group, if any), or after the last child of the Edit.
    auto parent = edit.state;
    auto preceding = edit.state.getChild (edit.state.getNumChildren() - 1);
    if (index < tracks.size())
    {
        parent = tracks[index]->state.getParent();
        preceding = tracks[index]->state.getSibling (-1);
    }

    const auto inserted = edit.insertTrack (state, parent, preceding, nullptr);
    auto* audioTrack = dynamic_cast<tracktion::AudioTrack*> (inserted.get());
    if (audioTrack == nullptr)
        throw std::runtime_error ("Tracktion did not create the track (track limit reached?)");

    return audioTrack;
}

std::optional<std::string> trackMoveProblem (tracktion::Edit& edit, tracktion::Track& track, int index)
{
    auto others = displayTracks (edit);
    if (others.indexOf (&track) == index)
        return std::nullopt;
    if (isGroup (track))
        return "a group cannot be moved yet";

    // The track stays in its group (or in none) in front of a sibling or behind everything in the group. Any other
    // place is in another group, which may be one nested in the track's own group.
    others.removeFirstMatchingValue (&track);
    const auto* group = parentGroup (track);
    const auto* below = others[index];
    const auto* above = others[index - 1];
    const auto isInGroup = [group] (const tracktion::Track* other)
    { return other != nullptr && (group == nullptr || other->isAChildOf (*group)); };
    const bool beforeSibling = below != nullptr && parentGroup (*below) == group;
    const bool atEnd = !isInGroup (below) && (group == nullptr || above == group || isInGroup (above));
    if (beforeSibling || atEnd)
        return std::nullopt;
    return isInGroup (below) ? "a track cannot be moved into a group yet (track.group makes a new group)"
                             : "a track cannot be moved out of its group yet (track.ungroup dissolves the group)";
}

void moveTrack (tracktion::Edit& edit, tracktion::Track& track, int index)
{
    auto others = displayTracks (edit);
    jassert (index >= 0 && index < others.size());
    if (others.indexOf (&track) == index)
        return;
    if (const auto problem = trackMoveProblem (edit, track, index))
        throw std::runtime_error ("Cannot move the track: " + *problem);

    // In front of the sibling at `index`, else behind the last sibling.
    auto parent = track.state.getParent();
    others.removeFirstMatchingValue (&track);
    const auto current = parent.indexOf (track.state);
    int target = 0; // the track's index in `parent` after the move
    if (const auto* below = others[index]; below != nullptr && below->state.getParent() == parent)
    {
        const auto next = parent.indexOf (below->state);
        target = current < next ? next - 1 : next;
    }
    else
    {
        for (const auto* other : others)
            if (other->state.getParent() == parent)
                target = parent.indexOf (other->state);
    }
    parent.moveChild (current, target, &edit.getUndoManager());
}

tracktion::FolderTrack::Ptr groupTracks (tracktion::Edit& edit, const std::vector<tracktion::Track*>& tracks,
                                         const juce::String& name)
{
    // Kept alive while they are out of the tree: Tracktion then puts the same Track objects (with their clips and
    // running plugins) into the group instead of creating new ones.
    std::vector<tracktion::Track::Ptr> members;
    for (auto* track : displayTracks (edit))
        if (std::find (tracks.begin(), tracks.end(), track) != tracks.end())
            members.emplace_back (track);
    jassert (!members.empty() && members.size() == tracks.size());

    // Build the complete group state first (see insertTrack()). The fader makes the folder a submix.
    juce::ValueTree state (tracktion::IDs::FOLDERTRACK);
    state.setProperty (tracktion::IDs::name, name, nullptr);
    state.appendChild (audio::TrackFaderPlugin::create(), nullptr);

    auto parent = members.front()->state.getParent();
    const auto inserted = edit.insertTrack (state, parent, members.front()->state.getSibling (-1), nullptr);
    tracktion::FolderTrack::Ptr group = dynamic_cast<tracktion::FolderTrack*> (inserted.get());
    if (group == nullptr)
        throw std::runtime_error ("Tracktion did not create the group");

    auto* undoManager = &edit.getUndoManager();
    for (const auto& member : members)
    {
        jassert (member->state.getParent() == parent);
        parent.removeChild (member->state, undoManager);
        group->state.appendChild (member->state, undoManager);
    }
    return group;
}

void ungroupTracks (tracktion::Edit& edit, tracktion::FolderTrack& group)
{
    const tracktion::Track::Ptr keepAlive = &group;
    std::vector<tracktion::Track::Ptr> members; // kept alive, see groupTracks()
    for (auto* track : group.getAllSubTracks (false))
        members.emplace_back (track);

    for (auto* plugin : group.pluginList)
    {
        // As track.delete (ADR-063): undoing brings the group's plugins back as they are now. Edit::deleteTrack()
        // closes the editor windows of a folder's tracks, but not the folder's own.
        storePluginStateOutsideUndo (*plugin);
        if (auto* external = dynamic_cast<tracktion::ExternalPlugin*> (plugin))
            external->hideWindowForShutdown();
    }

    auto* undoManager = &edit.getUndoManager();
    auto parent = group.state.getParent();
    auto position = parent.indexOf (group.state);
    for (const auto& member : members)
    {
        group.state.removeChild (member->state, undoManager);
        parent.addChild (member->state, ++position, undoManager);
    }
    edit.deleteTrack (&group);
}
} // namespace vibe::model
