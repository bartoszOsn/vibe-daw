#include "AudioClipCommands.h"

#include "ClipCommandSupport.h"

#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/AudioFiles.h"
#include "vibe/model/ProjectFile.h"
#include "vibe/model/Tracks.h"

#include <stdexcept>
#include <string>

namespace vibe::commands
{
namespace
{
namespace sc = vibe::schema::commands;
using namespace clip_support;

const std::string filePathParam = "params.filePath";

/** Maps an audio file failure: missing file -> not_found and I/O -> io_error (data.path = the file system path);
    unsupported content -> invalid_params (data.path = the parameter, dispatcher convention). */
[[noreturn]] void fail (const model::AudioFileFailure& failure)
{
    switch (failure.error)
    {
    case model::AudioFileError::notFound:
        throw CommandFailure (ErrorCode::notFound, failure.message + ": " + failure.path,
                              nlohmann::json{{"path", failure.path}});
    case model::AudioFileError::unsupported:
        throw invalidParam (filePathParam, failure.message + ": " + failure.path);
    case model::AudioFileError::ioError:
        break;
    }
    throw CommandFailure (ErrorCode::ioError, failure.message, nlohmann::json{{"path", failure.path}});
}

tracktion::AudioTrack& requireAudioTrack (tracktion::Edit& edit, const std::string& trackId)
{
    auto* track = model::findTrack (edit, trackId);
    if (track == nullptr)
        throw CommandFailure (ErrorCode::trackNotFound, "No track with id \"" + trackId + "\"",
                              nlohmann::json{{"trackId", trackId}});

    if (model::trackKind (*track) != schema::TrackKind::audio)
        throw invalidParam ("params.trackId",
                            "track \"" + trackId + "\" is a MIDI track; audio clips can only be on audio tracks");

    return *track;
}

juce::File requireAbsoluteFile (const std::string& path)
{
    if (path.empty() || path.find ('\0') != std::string::npos)
        throw invalidParam (filePathParam, "must be a non-empty absolute file path");
    if (model::absolutePathProblem (path))
        throw invalidParam (filePathParam, "must be an absolute file path ('~' is not expanded): " + path);
    return juce::File (toJuceString (path));
}

/** Clip name: the file name without extension (at most maxClipNameLength characters), or `fallback` if blank. */
juce::String clipNameFor (const juce::File& file, const juce::String& fallback)
{
    const auto name = file.getFileNameWithoutExtension().substring (0, model::maxClipNameLength);
    return model::clipNameProblem (name) ? fallback : name;
}
} // namespace

void registerAudioClipCommands (CommandDispatcher& dispatcher)
{
    dispatcher.registerHandler<sc::ClipImportAudio> (
        [] (CommandContext& context, const schema::ClipImportAudioParams& params)
        {
            auto& project = context.requireProject();
            auto& edit = project.edit();
            auto& track = requireAudioTrack (edit, params.trackId);
            const auto source = requireAbsoluteFile (params.filePath);

            // Validate everything before anything is written: the header gives the length for the overlap check.
            auto probed = model::probeAudioFile (source);
            if (const auto* problem = std::get_if<model::AudioFileFailure> (&probed))
                fail (*problem);
            const auto lengthSeconds = std::get<model::AudioFileInfo> (probed).lengthInSeconds();
            requireFreeSpan (track, model::audioClipSpan (edit, params.start, lengthSeconds), nullptr, "params.start");
            requireRoomForClip (track);

            auto stored = model::storeAudioFile (project, source);
            if (const auto* problem = std::get_if<model::AudioFileFailure> (&stored))
                fail (*problem);
            const auto& file = std::get<model::StoredAudioFile> (stored);

            // The stored copy is what plays; recheck in case the source changed since it was probed.
            if (file.info.lengthInSeconds() != lengthSeconds)
                requireFreeSpan (track, model::audioClipSpan (edit, params.start, file.info.lengthInSeconds()), nullptr,
                                 "params.start");

            const auto clip = model::insertAudioClip (track, clipNameFor (source, track.getName()), file, params.start);
            if (clip == nullptr)
                throw std::runtime_error ("Tracktion did not create the audio clip");

            return schema::ClipImportAudioResult{model::toSchemaClip (*clip)};
        });
}
} // namespace vibe::commands
