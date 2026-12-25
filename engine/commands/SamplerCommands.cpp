#include "SamplerCommands.h"

#include "ClipCommandSupport.h"
#include "GestureSupport.h"

#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/AudioFiles.h"
#include "vibe/model/Devices.h"
#include "vibe/model/ProjectFile.h"
#include "vibe/model/Sampler.h"

#include <algorithm>
#include <cmath>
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
constexpr std::int64_t maxChokeGroup = 16;
constexpr std::int64_t defaultFirstKitNote = 36;
constexpr std::int64_t defaultPeakPoints = 256;
constexpr std::int64_t maxPeakPoints = 8192;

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
        if (juce::File (toJuceString (failure.path)).hasFileExtension ("mp3"))
            throw invalidParam (parameterPath,
                                "MP3 files are not supported; convert the file to WAV, AIFF or FLAC: " + failure.path);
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

/** Writes the values that `input` (SamplerSoundInput or SamplerUpdateSoundParams) gives into `sound` and checks them,
    except start and end (setRange()). `path` is where `input` is in the params. */
template <typename Input>
void setValues (schema::SamplerSound& sound, const Input& input, const std::string& path)
{
    sound.rootNote = noteParam (input.rootNote, sound.rootNote, path + ".rootNote");
    sound.lowNote = noteParam (input.lowNote, sound.lowNote, path + ".lowNote");
    sound.highNote = noteParam (input.highNote, sound.highNote, path + ".highNote");
    if (sound.lowNote > sound.highNote)
        throw invalidParam (path + (input.highNote && !input.lowNote ? ".highNote" : ".lowNote"),
                            "lowNote (" + std::to_string (sound.lowNote) + ") must not be above highNote (" +
                                std::to_string (sound.highNote) + ")");
    sound.gainDb = input.gainDb.value_or (sound.gainDb);
    if (!(sound.gainDb >= minGainDb && sound.gainDb <= maxGainDb))
        throw invalidParam (path + ".gainDb", "must be between -48 and 48 dB");
    sound.pan = input.pan.value_or (sound.pan);
    if (!(sound.pan >= -1.0 && sound.pan <= 1.0))
        throw invalidParam (path + ".pan", "must be between -1 and 1");
    sound.chokeGroup = input.chokeGroup.value_or (sound.chokeGroup);
    if (sound.chokeGroup < 0 || sound.chokeGroup > maxChokeGroup)
        throw invalidParam (path + ".chokeGroup", "must be 0 (no group) or 1..16");
    if (input.name)
    {
        const auto name = toJuceString (*input.name);
        if (const auto problem = model::clipNameProblem (name))
            throw invalidParam (path + ".name", *problem);
        sound.name = name.trim().toStdString();
    }
}

/** Sets the start and end that `input` gives. `lengthSeconds` is the length of the file, if it can be read; an end at
    or behind it is stored as "the end of the file". */
template <typename Input>
void setRange (schema::SamplerSound& sound, const Input& input, std::optional<double> lengthSeconds,
               const std::string& path)
{
    if (!input.startSeconds && !input.endSeconds)
        return;
    sound.startSeconds = input.startSeconds.value_or (sound.startSeconds);
    if (input.endSeconds)
        sound.endSeconds = input.endSeconds;
    if (!(sound.startSeconds >= 0.0) || !std::isfinite (sound.startSeconds))
        throw invalidParam (path + ".startSeconds", "must be >= 0");
    if (sound.endSeconds && !(*sound.endSeconds > sound.startSeconds))
        throw invalidParam (path + (input.endSeconds ? ".endSeconds" : ".startSeconds"),
                            "the end (" + std::to_string (*sound.endSeconds) + " s) must be after the start (" +
                                std::to_string (sound.startSeconds) + " s)");
    if (!lengthSeconds)
        return;
    if (sound.startSeconds >= *lengthSeconds)
        throw invalidParam (path + (input.startSeconds ? ".startSeconds" : ".endSeconds"),
                            "the start must be before the end of the file (" + std::to_string (*lengthSeconds) + " s)");
    if (sound.endSeconds && *sound.endSeconds >= *lengthSeconds)
        sound.endSeconds.reset();
}

/** Sets the file of `sound` to `filePath` (checked, decoded and, if it is an outside file, copied into the store), its
    name to that of the file, and start and end to all of it. Returns the length of the file in seconds. */
double setFile (CommandContext& context, model::Project& project, audio::BuiltinSamplerPlugin& sampler,
                const std::vector<schema::SamplerSound>& current, schema::SamplerSound& sound,
                const std::string& filePath, const std::string& filePathPath)
{
    sound.startSeconds = 0.0;
    sound.endSeconds.reset();
    // The header is checked already; this fails if the audio cannot be read or is too long for the sampler.
    const auto decodedLength = [&] (const juce::File& file)
    {
        const auto loaded = sampler.preloadFile (file);
        if (!loaded)
            throw invalidParam (filePathPath, "the audio file cannot be read or is too long: " + filePath);
        return loaded->lengthSeconds();
    };

    if (filePath.empty() || filePath.find ('\0') != std::string::npos)
        throw invalidParam (filePathPath, "must be a non-empty absolute file path or a project audio file");

    if (const auto storeName = storeFileNameOf (filePath))
    {
        // A file the project's store already holds: reuse it (and the name of a current sound playing it, first of all
        // the one `sound` is).
        const auto stored =
            project.audioRoot().getChildFile (model::projectFiles::audioFolderName).getChildFile (*storeName);
        if (const auto probed = model::probeAudioFile (stored);
            const auto* problem = std::get_if<model::AudioFileFailure> (&probed))
            fail (*problem, filePathPath);
        if (sound.audioFile != filePath)
        {
            sound.audioFile = filePath;
            sound.name = stored.getFileNameWithoutExtension().toStdString();
            for (const auto& existing : current)
                if (existing.audioFile == filePath)
                    sound.name = existing.name;
        }
        return decodedLength (stored);
    }

    if (model::absolutePathProblem (filePath))
        throw invalidParam (filePathPath, "must be an absolute file path ('~' is not expanded) or a project audio file "
                                          "(audio/<sha256>.<ext>): " +
                                              filePath);
    const juce::File source (toJuceString (filePath));
    if (const auto probed = model::probeAudioFile (source);
        const auto* problem = std::get_if<model::AudioFileFailure> (&probed))
        fail (*problem, filePathPath);

    auto stored = model::storeAudioFile (project, source, [&context] (const std::function<void()>& work)
                                         { context.runInBackground (work); });
    if (const auto* problem = std::get_if<model::AudioFileFailure> (&stored))
        fail (*problem, filePathPath);
    const auto length = decodedLength (std::get<model::StoredAudioFile> (stored).file);
    sound.audioFile = std::get<model::StoredAudioFile> (stored).relativePath;
    sound.name = source.getFileNameWithoutExtension().toStdString();
    return length;
}

/** A new sound (without id) as it will be stored. */
schema::SamplerSound prepareSound (CommandContext& context, model::Project& project,
                                   audio::BuiltinSamplerPlugin& sampler,
                                   const std::vector<schema::SamplerSound>& current,
                                   const schema::SamplerSoundInput& input, const std::string& path)
{
    schema::SamplerSound sound;
    sound.rootNote = defaultRootNote;
    sound.lowNote = defaultLowNote;
    sound.highNote = defaultHighNote;
    setValues (sound, input, path); // cheap checks before the file is read
    const auto length = setFile (context, project, sampler, current, sound, input.filePath, path + ".filePath");
    setValues (sound, input, path); // the given name, not the file's
    setRange (sound, input, length, path);
    return sound;
}

/** sampler.setSounds: a sound given as a stored file without a name keeps the name of the current sound it stands for,
    also when several sounds play that file: one with the same settings, else the next one with the same file. The ids
    are matched in the same way (model::setSamplerSounds). */
void keepNames (std::vector<schema::SamplerSound> current, const std::vector<schema::SamplerSoundInput>& inputs,
                std::vector<schema::SamplerSound>& sounds)
{
    std::vector<bool> matched (sounds.size(), false);
    const auto match = [&] (bool sameSettings)
    {
        for (std::size_t i = 0; i < sounds.size(); ++i)
        {
            if (matched[i])
                continue;
            const auto takesName = !inputs[i].name && inputs[i].filePath == sounds[i].audioFile;
            const auto found = std::find_if (current.begin(), current.end(),
                                             [&] (const schema::SamplerSound& old)
                                             {
                                                 if (!sameSettings)
                                                     return old.audioFile == sounds[i].audioFile;
                                                 auto wanted = sounds[i];
                                                 wanted.id = old.id;
                                                 if (takesName)
                                                     wanted.name = old.name;
                                                 return wanted == old;
                                             });
            if (found == current.end())
                continue;
            if (takesName)
                sounds[i].name = found->name;
            matched[i] = true;
            current.erase (found);
        }
    };
    match (true);
    match (false);
}

/** limit_exceeded unless `count` more sounds fit. */
void requireRoom (const std::vector<schema::SamplerSound>& current, std::size_t count)
{
    if (current.size() + count > static_cast<std::size_t> (model::maxSamplerSounds))
        throw CommandFailure (ErrorCode::limitExceeded,
                              "A sampler holds at most " + std::to_string (model::maxSamplerSounds) +
                                  " samples (it has " + std::to_string (current.size()) + ")",
                              nlohmann::json{{"what", "samples"}, {"limit", model::maxSamplerSounds}});
}

schema::SamplerSound requireSound (audio::BuiltinSamplerPlugin& sampler, const std::string& deviceId,
                                   const std::string& soundId)
{
    for (auto& sound : model::samplerSounds (sampler))
        if (sound.id == soundId)
            return sound;
    throw CommandFailure (ErrorCode::notFound, "The sampler has no sample with id \"" + soundId + "\"",
                          nlohmann::json{{"deviceId", deviceId}, {"soundId", soundId}});
}

double roundPeak (float value)
{
    const auto rounded = std::round (static_cast<double> (value) * 1.0e6) / 1.0e6;
    return rounded == 0.0 ? 0.0 : rounded; // no -0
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
            const juce::ScopeGuard forget{[&sampler] { sampler.clearPreloadedFiles(); }};
            std::vector<schema::SamplerSound> sounds;
            for (std::size_t i = 0; i < params.sounds.size(); ++i)
                sounds.push_back (prepareSound (context, project, sampler, current, params.sounds[i],
                                                "params.sounds[" + std::to_string (i) + "]"));
            keepNames (current, params.sounds, sounds);

            model::setSamplerSounds (sampler, std::move (sounds));
            return schema::SamplerSetSoundsResult{params.deviceId, model::samplerSounds (sampler)};
        });

    dispatcher.registerHandler<sc::SamplerGetSounds> (
        [] (CommandContext& context, const schema::SamplerGetSoundsParams& params)
        {
            auto& sampler = requireSampler (context.requireProject().edit(), params.deviceId);
            return schema::SamplerGetSoundsResult{params.deviceId, model::samplerSounds (sampler)};
        });

    // T-147: single sounds. Files are validated and stored before the sampler changes, as in sampler.setSounds.
    dispatcher.registerHandler<sc::SamplerAddSound> (
        [] (CommandContext& context, const schema::SamplerAddSoundParams& params)
        {
            auto& project = context.requireProject();
            auto& sampler = requireSampler (project.edit(), params.deviceId);
            const auto current = model::samplerSounds (sampler);
            requireRoom (current, 1);
            const juce::ScopeGuard forget{[&sampler] { sampler.clearPreloadedFiles(); }};
            const auto sound = prepareSound (context, project, sampler, current, params.sound, "params.sound");
            return schema::SamplerAddSoundResult{model::addSamplerSounds (sampler, {sound}).front()};
        });

    dispatcher.registerHandler<sc::SamplerAddKit> (
        [] (CommandContext& context, const schema::SamplerAddKitParams& params)
        {
            auto& project = context.requireProject();
            auto& sampler = requireSampler (project.edit(), params.deviceId);
            const auto current = model::samplerSounds (sampler);
            const auto count = params.filePaths.size();
            const auto firstNote = noteParam (params.firstNote, defaultFirstKitNote, "params.firstNote");
            if (count == 0)
                throw invalidParam ("params.filePaths", "must not be empty");
            if (count > static_cast<std::size_t> (128 - firstNote))
                throw invalidParam ("params.filePaths", std::to_string (count) + " files from key " +
                                                            std::to_string (firstNote) + " go past key 127; at most " +
                                                            std::to_string (128 - firstNote) + " fit");
            requireRoom (current, count);

            const juce::ScopeGuard forget{[&sampler] { sampler.clearPreloadedFiles(); }};
            std::vector<schema::SamplerSound> sounds;
            for (std::size_t i = 0; i < count; ++i)
            {
                schema::SamplerSound sound;
                sound.rootNote = sound.lowNote = sound.highNote = firstNote + static_cast<std::int64_t> (i);
                setFile (context, project, sampler, current, sound, params.filePaths[i],
                         "params.filePaths[" + std::to_string (i) + "]");
                sounds.push_back (std::move (sound));
            }
            return schema::SamplerAddKitResult{model::addSamplerSounds (sampler, std::move (sounds))};
        });

    dispatcher.registerHandler<sc::SamplerUpdateSound> (
        [] (CommandContext& context, const schema::SamplerUpdateSoundParams& params)
        {
            auto& project = context.requireProject();
            auto& sampler = requireSampler (project.edit(), params.deviceId);
            auto sound = requireSound (sampler, params.deviceId, params.soundId);
            if (params.filePath && params.gesture)
                throw invalidParam ("params.filePath", "cannot be changed within a gesture");

            const juce::ScopeGuard forget{[&sampler] { sampler.clearPreloadedFiles(); }};
            setValues (sound, params, "params");
            std::optional<double> length;
            if (params.filePath)
            {
                length = setFile (context, project, sampler, model::samplerSounds (sampler), sound, *params.filePath,
                                  "params.filePath");
                setValues (sound, params, "params"); // the given name, not the file's
            }
            else if (const auto loaded = model::loadedSamplerSound (sampler, params.soundId))
                length = loaded->lengthSeconds();
            setRange (sound, params, length, "params");

            gesture_support::applyChange (
                context, params.gesture, sc::SamplerUpdateSound::name,
                "sampler:" + params.deviceId + ":" + params.soundId,
                [&] {
                    return model::storedValuesUndoRecorder (sampler.edit,
                                                            model::samplerSoundValues (sampler, params.soundId));
                },
                [&] (model::ChangeMode mode) { model::updateSamplerSound (sampler, sound, mode); });
            return schema::SamplerUpdateSoundResult{requireSound (sampler, params.deviceId, params.soundId)};
        });

    dispatcher.registerHandler<sc::SamplerRemoveSound> (
        [] (CommandContext& context, const schema::SamplerRemoveSoundParams& params)
        {
            auto& sampler = requireSampler (context.requireProject().edit(), params.deviceId);
            requireSound (sampler, params.deviceId, params.soundId);
            model::removeSamplerSound (sampler, params.soundId);
            return schema::SamplerRemoveSoundResult{params.soundId};
        });

    // From the decoded audio the sampler plays: exact and without reading the file again.
    dispatcher.registerHandler<sc::SamplerGetPeaks> (
        [] (CommandContext& context, const schema::SamplerGetPeaksParams& params)
        {
            auto& sampler = requireSampler (context.requireProject().edit(), params.deviceId);
            const auto sound = requireSound (sampler, params.deviceId, params.soundId);
            const auto points = params.points.value_or (defaultPeakPoints);
            if (points < 1 || points > maxPeakPoints)
                throw invalidParam ("params.points", "must be 1..8192");
            const auto loaded = model::loadedSamplerSound (sampler, params.soundId);
            if (!loaded)
            {
                const auto file = model::samplerSoundFile (sampler, sound);
                throw CommandFailure (ErrorCode::ioError,
                                      std::string (file.existsAsFile() ? "Cannot read the sample's audio file: "
                                                                       : "The sample's audio file is missing: ") +
                                          file.getFullPathName().toStdString(),
                                      nlohmann::json{{"path", file.getFullPathName().toStdString()}});
            }

            schema::SamplerGetPeaksResult result;
            result.soundId = params.soundId;
            result.lengthSeconds = loaded->lengthSeconds();
            result.points = points;
            const auto length = static_cast<std::int64_t> (loaded->samples.getNumSamples());
            for (int channel = 0; channel < loaded->samples.getNumChannels(); ++channel)
            {
                const auto* samples = loaded->samples.getReadPointer (channel);
                schema::PeakChannel peaks;
                for (std::int64_t i = 0; i < points; ++i)
                {
                    // At least one sample each, also when there are more points than samples.
                    const auto from = std::min (i * length / points, length - 1);
                    const auto to = std::max (from + 1, (i + 1) * length / points);
                    const auto range =
                        juce::FloatVectorOperations::findMinAndMax (samples + from, static_cast<int> (to - from));
                    peaks.min.push_back (roundPeak (range.getStart()));
                    peaks.max.push_back (roundPeak (range.getEnd()));
                }
                result.channels.push_back (std::move (peaks));
            }
            return result;
        });
}
} // namespace vibe::commands
