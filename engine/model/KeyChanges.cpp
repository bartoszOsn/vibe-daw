#include "vibe/model/KeyChanges.h"

#include "vibe/model/Clips.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace vibe::model
{
namespace
{
/** Starts closer than this are the same place. */
constexpr double startTolerance = 1.0e-6;

const juce::Identifier listType ("VIBEKEYCHANGES");
const juce::Identifier changeType ("KEYCHANGE");
const juce::Identifier startProperty ("start");
const juce::Identifier rootProperty ("root");
const juce::Identifier scaleProperty ("scale");

bool samePlace (double a, double b)
{
    return std::abs (a - b) < startTolerance;
}

template <typename Enum>
juce::String textOf (Enum value)
{
    return juce::String (std::string (schema::toString (value)));
}

template <typename Enum>
std::optional<Enum> valueOf (std::span<const Enum> all, const juce::var& text)
{
    const auto wanted = text.toString();
    const auto found = std::find_if (all.begin(), all.end(), [&] (Enum value) { return textOf (value) == wanted; });
    return found != all.end() ? std::optional (*found) : std::nullopt;
}

std::optional<schema::KeyChange> read (const juce::ValueTree& state)
{
    const auto root = valueOf (theory::allRoots(), state[rootProperty]);
    const auto scale = valueOf (theory::allScales(), state[scaleProperty]);
    const auto start = static_cast<double> (state[startProperty]);
    if (!state.hasType (changeType) || !root || !scale || !std::isfinite (start) || start < 0.0)
        return std::nullopt;

    schema::KeyChange change;
    change.id = tracktion::EditItemID::fromID (state).toString().toStdString();
    change.start = roundBeats (start);
    change.root = *root;
    change.scale = *scale;
    const theory::Key key{*root, *scale};
    change.name = theory::nameOf (key);
    change.notes = theory::noteNamesOf (key);
    return change;
}

schema::KeyChange readWritten (const juce::ValueTree& state)
{
    if (auto change = read (state))
        return *change;
    throw std::logic_error ("a key change cannot be read back");
}

juce::ValueTree stateOf (const tracktion::Edit& edit, const std::string& id)
{
    for (const auto& child : edit.state.getChildWithName (listType))
        if (const auto change = read (child); change && change->id == id)
            return child;
    throw std::logic_error ("no key change with id " + id);
}
} // namespace

std::vector<schema::KeyChange> keyChangesOf (const tracktion::Edit& edit)
{
    std::vector<schema::KeyChange> changes;
    for (const auto& child : edit.state.getChildWithName (listType))
        if (auto change = read (child))
            changes.push_back (std::move (*change));
    std::stable_sort (changes.begin(), changes.end(), [] (const auto& a, const auto& b) { return a.start < b.start; });
    return changes;
}

std::optional<schema::KeyChange> findKeyChange (const tracktion::Edit& edit, const std::string& id)
{
    for (auto& change : keyChangesOf (edit))
        if (change.id == id)
            return change;
    return std::nullopt;
}

std::optional<schema::KeyChange> keyChangeStartingAt (const tracktion::Edit& edit, double beats)
{
    for (auto& change : keyChangesOf (edit))
        if (samePlace (change.start, beats))
            return change;
    return std::nullopt;
}

schema::KeyChange setKey (tracktion::Edit& edit, double beats, theory::Key key)
{
    auto& undo = edit.getUndoManager();
    const auto usual = theory::usualSpelling (key);
    if (const auto existing = keyChangeStartingAt (edit, beats))
    {
        auto state = stateOf (edit, existing->id);
        state.setProperty (rootProperty, textOf (usual.root), &undo);
        state.setProperty (scaleProperty, textOf (usual.scale), &undo);
        return readWritten (state);
    }

    juce::ValueTree state (changeType);
    edit.createNewItemID().writeID (state, nullptr);
    state.setProperty (startProperty, roundBeats (beats), nullptr);
    state.setProperty (rootProperty, textOf (usual.root), nullptr);
    state.setProperty (scaleProperty, textOf (usual.scale), nullptr);
    edit.state.getOrCreateChildWithName (listType, &undo).appendChild (state, &undo);
    return readWritten (state);
}

schema::KeyChange moveKeyChange (tracktion::Edit& edit, const std::string& id, double beats)
{
    auto state = stateOf (edit, id);
    if (!samePlace (static_cast<double> (state[startProperty]), beats))
        state.setProperty (startProperty, roundBeats (beats), &edit.getUndoManager());
    return readWritten (state);
}

void removeKeyChange (tracktion::Edit& edit, const std::string& id)
{
    const auto state = stateOf (edit, id);
    state.getParent().removeChild (state, &edit.getUndoManager());
}
} // namespace vibe::model
