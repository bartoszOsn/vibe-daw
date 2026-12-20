#include "SamplerCommands.h"

#include "ClipCommandSupport.h"

#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/AudioFiles.h"
#include "vibe/model/Devices.h"
#include "vibe/model/ProjectFile.h"
#include "vibe/model/Sampler.h"

#include <optional>
#include <string>
#include <vector>

namespace vibe::commands
{
namespace
{
namespace sc = vibe::schema::commands;
using clip_support::invalidParam;
using clip_support::toJuceString;

constexpr std::int64_t defaultRootNote = 60;
constexpr std::int64_t defaultLowNote = 0;
constexpr std::int64_t defaultHighNote = 127;
constexpr double minGainDb = -48.0;
constexpr double maxGainDb = 48.0;

/** The Sampler device with this id: device_not_found for an unknown id, invalid_params (params.deviceId) for
    another device. */
audio::BuiltinSamplerPlugin& requireSampler (tracktion::Edit& edit, const std::string& deviceId)
{
    const auto location = model::findDevice (edit, deviceId);
    if (!location)
        throw CommandFailure (ErrorCode::deviceNotFound, "No device with id \"" + deviceId + "\"",
                              nlohmann::json{{"deviceId", deviceId}});
    auto* sampler = model::asSampler (*location->plugin);
    if (sampler == nullptr)
    {
        const auto device = model::toSchemaDevice (*location->plugin);
        throw invalidParam ("params.deviceId",
                            "device \"" + deviceId + "\" (" + (device ? device->pluginId : std::string ("unknown")) +
                                ") is not a sampler (pluginId \"" + std::string (model::samplerPluginId) + "\")");
    }
    return *sampler;
}

/** Maps an audio file failure like clip.importAudio: missing file -> not_found and I/O -> io_error (data.path = the
    file system path); unsupported content -> invalid_params (data.path = the parameter). */
[[noreturn]] void fail (const model::AudioFileFailure& failure, const std::string& parameterPath)
{
    switch (failure.error)
    {
    case model::AudioFileError::notFound:
        throw CommandFailure (ErrorCode::notFound, failure.message + ": " + failure.path,
                              nlohmann::json{{"path", failure.path}});
    case model::AudioFileError::unsupported:
        throw invalidParam (parameterPath, failure.message + ": " + failure.path);
    case model::AudioFileError::ioError:
        break;
    }
    throw CommandFailure (ErrorCode::ioError, failure.message, nlohmann::json{{"path", failure.path}});
}

/** `audio/<store file name>` (a sound or clip the project already has): the store file name, else nullopt. */
std::optional<juce::String> storeFileNameOf (const std::string& filePath)
{
    const auto path = toJuceString (filePath);
    const auto prefix = juce::String (model::projectFiles::audioFolderName) + "/";
    if (!path.startsWith (prefix))
        return std::nullopt;
    const auto name = path.substring (prefix.length());
    return model::isStoreFileName (name) ? std::optional (name) : std::nullopt;
}

int64_t noteParam (const std::optional<std::int64_t>& value, std::int64_t fallback, const std::string& path)
{
    const auto note = value.value_or (fallback);
    if (note < 0 || note > 127) // schema range; checked again so the model never sees another value
        throw invalidParam (path, "must be a MIDI note 0..127");
    return note;
}

/** A sound as it will be stored, with its file validated and (for an outside file) copied into the store. */
schema::SamplerSound prepareSound (model::Project& project, const std::vector<schema::SamplerSound>& current,
                                   const schema::SamplerSoundInput& input, const std::string& path)
{
    schema::SamplerSound sound;
    sound.rootNote = noteParam (input.rootNote, defaultRootNote, path + ".rootNote");
    sound.lowNote = noteParam (input.lowNote, defaultLowNote, path + ".lowNote");
    sound.highNote = noteParam (input.highNote, defaultHighNote, path + ".highNote");
    if (sound.lowNote > sound.highNote)
        throw invalidParam (path + ".lowNote", "lowNote (" + std::to_string (sound.lowNote) +
                                                   ") must not be above highNote (" + std::to_string (sound.highNote) +
                                                   ")");
    sound.gainDb = input.gainDb.value_or (0.0);
    if (!(sound.gainDb >= minGainDb && sound.gainDb <= maxGainDb))
        throw invalidParam (path + ".gainDb", "must be between -48 and 48 dB");

    const auto filePathPath = path + ".filePath";
    const auto& filePath = input.filePath;
    if (filePath.empty() || filePath.find ('\0') != std::string::npos)
        throw invalidParam (filePathPath, "must be a non-empty absolute file path or a project audio file");

    if (const auto storeName = storeFileNameOf (filePath))
    {
        // A file the project's store already holds: reuse it (and the name of a current sound playing it).
        const auto stored =
            project.audioRoot().getChildFile (model::projectFiles::audioFolderName).getChildFile (*storeName);
        if (const auto probed = model::probeAudioFile (stored);
            const auto* problem = std::get_if<model::AudioFileFailure> (&probed))
            fail (*problem, filePathPath);
        sound.audioFile = filePath;
        sound.name = stored.getFileNameWithoutExtension().toStdString();
        for (const auto& existing : current)
            if (existing.audioFile == filePath)
                sound.name = existing.name;
        return sound;
    }

    if (model::absolutePathProblem (filePath))
        throw invalidParam (filePathPath, "must be an absolute file path ('~' is not expanded) or a project audio file "
                                          "(audio/<sha256>.<ext>): " +
                                              filePath);
    const juce::File source (toJuceString (filePath));
    if (const auto probed = model::probeAudioFile (source);
        const auto* problem = std::get_if<model::AudioFileFailure> (&probed))
        fail (*problem, filePathPath);

    auto stored = model::storeAudioFile (project, source);
    if (const auto* problem = std::get_if<model::AudioFileFailure> (&stored))
        fail (*problem, filePathPath);
    sound.audioFile = std::get<model::StoredAudioFile> (stored).relativePath;
    sound.name = source.getFileNameWithoutExtension().toStdString();
    return sound;
}
} // namespace

void registerSamplerCommands (CommandDispatcher& dispatcher)
{
    dispatcher.registerHandler<sc::SamplerSetSounds> (
        [] (CommandContext& context, const schema::SamplerSetSoundsParams& params)
        {
            auto& project = context.requireProject();
            auto& sampler = requireSampler (project.edit(), params.deviceId);
            if (params.sounds.size() > static_cast<std::size_t> (model::maxSamplerSounds))
                throw invalidParam ("params.sounds", "at most " + std::to_string (model::maxSamplerSounds) +
                                                         " samples (got " + std::to_string (params.sounds.size()) +
                                                         ")");

            // Validate (and store) every file before the sampler changes: a failure leaves the sounds as they were.
            // Stored copies stay in audio/ (never deleted, like clip.importAudio's).
            const auto current = model::samplerSounds (sampler);
            std::vector<schema::SamplerSound> sounds;
            for (std::size_t i = 0; i < params.sounds.size(); ++i)
                sounds.push_back (
                    prepareSound (project, current, params.sounds[i], "params.sounds[" + std::to_string (i) + "]"));

            model::setSamplerSounds (sampler, sounds);
            return schema::SamplerSetSoundsResult{params.deviceId, model::samplerSounds (sampler)};
        });

    dispatcher.registerHandler<sc::SamplerGetSounds> (
        [] (CommandContext& context, const schema::SamplerGetSoundsParams& params)
        {
            auto& sampler = requireSampler (context.requireProject().edit(), params.deviceId);
            return schema::SamplerGetSoundsResult{params.deviceId, model::samplerSounds (sampler)};
        });
}
} // namespace vibe::commands
