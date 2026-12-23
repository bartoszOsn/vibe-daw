#include "vibe/model/Sampler.h"

namespace vibe::model
{
namespace
{
namespace IDs = tracktion::IDs;

std::vector<audio::BuiltinSamplerPlugin*> samplersOf (tracktion::Edit& edit)
{
    std::vector<audio::BuiltinSamplerPlugin*> result;
    for (auto* plugin : tracktion::getAllPlugins (edit, false))
        if (auto* sampler = asSampler (*plugin))
            result.push_back (sampler);
    return result;
}

juce::ValueTree soundState (const schema::SamplerSound& sound)
{
    return tracktion::createValueTree (
        IDs::SOUND, IDs::source, juce::String::fromUTF8 (sound.audioFile.c_str()), IDs::name,
        juce::String::fromUTF8 (sound.name.c_str()), IDs::keyNote, static_cast<int> (sound.rootNote), IDs::minNote,
        static_cast<int> (sound.lowNote), IDs::maxNote, static_cast<int> (sound.highNote), IDs::gainDb, sound.gainDb);
}
} // namespace

audio::BuiltinSamplerPlugin* asSampler (tracktion::Plugin& plugin) noexcept
{
    return dynamic_cast<audio::BuiltinSamplerPlugin*> (&plugin);
}

std::vector<schema::SamplerSound> samplerSounds (audio::BuiltinSamplerPlugin& sampler)
{
    std::vector<schema::SamplerSound> result;
    for (const auto& child : sampler.state)
    {
        if (!child.hasType (IDs::SOUND))
            continue;
        schema::SamplerSound sound;
        sound.audioFile = child[IDs::source].toString().toStdString();
        sound.name = child[IDs::name].toString().toStdString();
        sound.rootNote = static_cast<int> (child[IDs::keyNote]);
        sound.lowNote = static_cast<int> (child[IDs::minNote]);
        sound.highNote = static_cast<int> (child[IDs::maxNote]);
        sound.gainDb = static_cast<double> (child[IDs::gainDb]);
        result.push_back (std::move (sound));
    }
    return result;
}

bool setSamplerSounds (audio::BuiltinSamplerPlugin& sampler, const std::vector<schema::SamplerSound>& sounds)
{
    if (samplerSounds (sampler) == sounds)
        return false;

    auto* undoManager = &sampler.edit.getUndoManager();
    for (int i = sampler.state.getNumChildren(); --i >= 0;)
        if (sampler.state.getChild (i).hasType (IDs::SOUND))
            sampler.state.removeChild (i, undoManager);
    for (const auto& sound : sounds)
        sampler.state.appendChild (soundState (sound), undoManager);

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
