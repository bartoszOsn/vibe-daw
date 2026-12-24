#include "vibe/model/Sampler.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>

namespace vibe::model
{
namespace
{
namespace IDs = tracktion::IDs;
namespace Own = audio::SamplerProperties;
using Sampler = audio::BuiltinSamplerPlugin;

/** The number of the newest sound id of a sampler (in its state): ids of removed sounds are not used again. */
const juce::Identifier lastSoundNumber ("lastSoundNumber");

std::vector<audio::BuiltinSamplerPlugin*> samplersOf (tracktion::Edit& edit)
{
    std::vector<audio::BuiltinSamplerPlugin*> result;
    for (auto* plugin : tracktion::getAllPlugins (edit, false))
        if (auto* sampler = asSampler (*plugin))
            result.push_back (sampler);
    return result;
}

std::string idOf (int soundNumber)
{
    return "s" + std::to_string (soundNumber);
}

/** The SOUND children of the sampler. */
std::vector<juce::ValueTree> soundStates (Sampler& sampler)
{
    std::vector<juce::ValueTree> result;
    for (const auto& child : sampler.state)
        if (child.hasType (IDs::SOUND))
            result.push_back (child);
    return result;
}

/** The SOUND child with this id, or an invalid tree. */
juce::ValueTree findSoundState (Sampler& sampler, std::string_view soundId)
{
    const auto states = soundStates (sampler);
    const auto numbers = Sampler::soundNumbers (sampler.state);
    for (std::size_t i = 0; i < states.size(); ++i)
        if (idOf (numbers[i]) == soundId)
            return states[i];
    return {};
}

schema::SamplerSound toSound (const juce::ValueTree& state, int soundNumber)
{
    schema::SamplerSound sound;
    sound.id = idOf (soundNumber);
    sound.audioFile = state[IDs::source].toString().toStdString();
    sound.name = state[IDs::name].toString().toStdString();
    sound.rootNote = static_cast<int> (state[IDs::keyNote]);
    sound.lowNote = static_cast<int> (state[IDs::minNote]);
    sound.highNote = static_cast<int> (state[IDs::maxNote]);
    sound.gainDb = static_cast<double> (state[IDs::gainDb]);
    sound.pan = static_cast<double> (state[Own::pan]);
    sound.startSeconds = static_cast<double> (state[Own::startSeconds]);
    if (const auto end = static_cast<double> (state[Own::endSeconds]); end > 0.0)
        sound.endSeconds = end;
    sound.chokeGroup = static_cast<int> (state[Own::chokeGroup]);
    return sound;
}

/** The properties of `sound`, without its id. */
std::vector<std::pair<juce::Identifier, juce::var>> propertiesOf (const schema::SamplerSound& sound)
{
    return {{IDs::source, juce::String::fromUTF8 (sound.audioFile.c_str())},
            {IDs::name, juce::String::fromUTF8 (sound.name.c_str())},
            {IDs::keyNote, static_cast<int> (sound.rootNote)},
            {IDs::minNote, static_cast<int> (sound.lowNote)},
            {IDs::maxNote, static_cast<int> (sound.highNote)},
            {IDs::gainDb, sound.gainDb},
            {Own::pan, sound.pan},
            {Own::startSeconds, sound.startSeconds},
            {Own::endSeconds, sound.endSeconds.value_or (0.0)},
            {Own::chokeGroup, static_cast<int> (sound.chokeGroup)}};
}

juce::ValueTree newSoundState (const schema::SamplerSound& sound)
{
    juce::ValueTree state (IDs::SOUND);
    state.setProperty (Own::soundId, juce::String (sound.id), nullptr);
    for (const auto& [property, value] : propertiesOf (sound))
        state.setProperty (property, value, nullptr);
    return state;
}

/** Writes the ids of sounds that have none yet into the state: call before the order or number of sounds changes. */
void writeSoundIds (Sampler& sampler)
{
    auto states = soundStates (sampler);
    const auto numbers = Sampler::soundNumbers (sampler.state);
    for (std::size_t i = 0; i < states.size(); ++i)
        states[i].setProperty (Own::soundId, juce::String (idOf (numbers[i])), &sampler.edit.getUndoManager());
}

/** Gives a new id to every sound without one (call before the current sounds are removed). */
void assignNewIds (Sampler& sampler, std::vector<schema::SamplerSound>& sounds)
{
    auto last = static_cast<int> (sampler.state[lastSoundNumber]);
    for (const auto number : Sampler::soundNumbers (sampler.state))
        last = std::max (last, number);
    for (auto& sound : sounds)
        if (sound.id.empty())
            sound.id = idOf (++last);
    sampler.state.setProperty (lastSoundNumber, last, &sampler.edit.getUndoManager());
}

bool equalExceptId (schema::SamplerSound a, const schema::SamplerSound& b)
{
    a.id = b.id;
    return a == b;
}
} // namespace

audio::BuiltinSamplerPlugin* asSampler (tracktion::Plugin& plugin) noexcept
{
    return dynamic_cast<audio::BuiltinSamplerPlugin*> (&plugin);
}

std::vector<schema::SamplerSound> samplerSounds (audio::BuiltinSamplerPlugin& sampler)
{
    std::vector<schema::SamplerSound> result;
    const auto states = soundStates (sampler);
    const auto numbers = Sampler::soundNumbers (sampler.state);
    for (std::size_t i = 0; i < states.size(); ++i)
        result.push_back (toSound (states[i], numbers[i]));
    return result;
}

std::string samplerSoundsHash (audio::BuiltinSamplerPlugin& sampler)
{
    const auto sounds = samplerSounds (sampler);
    if (sounds.empty())
        return {};
    // FNV-1a 64-bit, as Clip.notesHash.
    std::uint64_t hash = 14695981039346656037ULL;
    for (const auto c : nlohmann::json (sounds).dump (-1, ' ', false, nlohmann::json::error_handler_t::replace))
    {
        hash ^= static_cast<unsigned char> (c);
        hash *= 1099511628211ULL;
    }
    char buffer[32];
    std::snprintf (buffer, sizeof (buffer), "%016llx", static_cast<unsigned long long> (hash));
    return buffer;
}

std::optional<audio::BuiltinSamplerPlugin::LoadedSound> loadedSamplerSound (audio::BuiltinSamplerPlugin& sampler,
                                                                            std::string_view soundId)
{
    sampler.loadPendingSounds();
    for (const auto number : Sampler::soundNumbers (sampler.state))
        if (idOf (number) == soundId)
            return sampler.loadedSound (number);
    return std::nullopt;
}

juce::File samplerSoundFile (audio::BuiltinSamplerPlugin& sampler, const schema::SamplerSound& sound)
{
    return tracktion::SourceFileReference::findFileFromString (sampler.edit,
                                                               juce::String::fromUTF8 (sound.audioFile.c_str()));
}

bool setSamplerSounds (audio::BuiltinSamplerPlugin& sampler, std::vector<schema::SamplerSound> sounds)
{
    auto current = samplerSounds (sampler);
    if (std::equal (current.begin(), current.end(), sounds.begin(), sounds.end(), equalExceptId))
        return false;

    // Keep the ids of sounds that stay: equal ones first, then those with the same file.
    for (auto& sound : sounds)
        sound.id.clear();
    const auto sameFile = [] (const schema::SamplerSound& a, const schema::SamplerSound& b)
    { return a.audioFile == b.audioFile; };
    const auto keepIds = [&] (const auto& matches)
    {
        for (auto& sound : sounds)
        {
            if (!sound.id.empty())
                continue;
            const auto found = std::find_if (current.begin(), current.end(),
                                             [&] (const schema::SamplerSound& old) { return matches (old, sound); });
            if (found == current.end())
                continue;
            sound.id = found->id;
            current.erase (found);
        }
    };
    keepIds (equalExceptId);
    keepIds (sameFile);
    assignNewIds (sampler, sounds);

    auto* undoManager = &sampler.edit.getUndoManager();
    for (int i = sampler.state.getNumChildren(); --i >= 0;)
        if (sampler.state.getChild (i).hasType (IDs::SOUND))
            sampler.state.removeChild (i, undoManager);
    for (const auto& sound : sounds)
        sampler.state.appendChild (newSoundState (sound), undoManager);

    sampler.loadPendingSounds();
    return true;
}

std::vector<schema::SamplerSound> addSamplerSounds (audio::BuiltinSamplerPlugin& sampler,
                                                    std::vector<schema::SamplerSound> sounds)
{
    for (auto& sound : sounds)
        sound.id.clear();
    writeSoundIds (sampler);
    assignNewIds (sampler, sounds);
    for (const auto& sound : sounds)
        sampler.state.appendChild (newSoundState (sound), &sampler.edit.getUndoManager());
    sampler.loadPendingSounds();
    return sounds;
}

void updateSamplerSound (audio::BuiltinSamplerPlugin& sampler, const schema::SamplerSound& sound, ChangeMode mode)
{
    auto state = findSoundState (sampler, sound.id);
    if (!state.isValid())
        return;
    const auto before = propertiesOf (toSound (state, 0));
    const auto after = propertiesOf (sound);
    for (std::size_t i = 0; i < after.size(); ++i)
        if (after[i].second != before[i].second)
            state.setProperty (after[i].first, after[i].second, undoManagerFor (sampler.edit, mode));
    sampler.loadPendingSounds();
}

std::vector<StoredValue> samplerSoundValues (audio::BuiltinSamplerPlugin& sampler, std::string_view soundId)
{
    const auto state = findSoundState (sampler, soundId);
    if (!state.isValid())
        return {};
    return {{state, IDs::name, juce::String()}, {state, IDs::keyNote, 0},      {state, IDs::minNote, 0},
            {state, IDs::maxNote, 0},           {state, IDs::gainDb, 0.0},     {state, Own::pan, 0.0},
            {state, Own::startSeconds, 0.0},    {state, Own::endSeconds, 0.0}, {state, Own::chokeGroup, 0}};
}

bool removeSamplerSound (audio::BuiltinSamplerPlugin& sampler, std::string_view soundId)
{
    const auto state = findSoundState (sampler, soundId);
    if (!state.isValid())
        return false;
    writeSoundIds (sampler);
    std::vector<schema::SamplerSound> none;
    assignNewIds (sampler, none); // remembers the highest id, which may be the removed one
    sampler.state.removeChild (state, &sampler.edit.getUndoManager());
    sampler.loadPendingSounds();
    return true;
}

void loadPendingSamplerSounds (tracktion::Edit& edit)
{
    for (auto* sampler : samplersOf (edit))
        sampler->loadPendingSounds();
}

void reloadSamplerFiles (tracktion::Edit& edit)
{
    for (auto* sampler : samplersOf (edit))
        sampler->reloadSounds();
}
} // namespace vibe::model
