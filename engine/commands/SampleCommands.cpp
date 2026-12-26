#include "SampleCommands.h"

#include "SampleFileSupport.h"

#include "vibe/commands/CommandDispatcher.h"
#include "vibe/samples/PreviewPlayer.h"
#include "vibe/samples/SampleLibrary.h"

#include <cmath>
#include <string>
#include <utility>
#include <variant>

namespace vibe::commands
{
namespace
{
namespace sc = vibe::schema::commands;

CommandFailure invalidPath (const std::string& param, const std::string& reason)
{
    return CommandFailure (ErrorCode::invalidParams, param + ": " + reason, nlohmann::json{{"path", param}});
}

CommandFailure folderNotFound (const juce::File& folder, const std::string& reason)
{
    const auto path = folder.getFullPathName().toStdString();
    return CommandFailure (ErrorCode::notFound, reason + ": " + path, nlohmann::json{{"path", path}});
}

juce::File sampleFolder (CommandContext& context, const std::string& path)
{
    const auto folder = requireAbsolutePath (path, "params.path");
    if (!context.sampleLibrary().hasFolder (folder))
        throw folderNotFound (folder, "Not one of the user's sample folders (see samples.getFolders)");
    return folder;
}

juce::File insideSampleFolders (CommandContext& context, const std::string& path, const std::string& param)
{
    const auto folder = requireAbsolutePath (path, param);
    if (!context.sampleLibrary().contains (folder))
        throw folderNotFound (folder, "Not in the user's sample folders (see samples.getFolders)");
    return folder;
}

constexpr std::int64_t defaultPeakPoints = 256;
constexpr std::chrono::seconds peaksLimit{10};

schema::SamplePreview toSchema (const samples::PreviewPlayer::Status& status)
{
    const auto rounded = [] (double seconds) { return std::round (seconds * 1.0e4) / 1.0e4; };
    schema::SamplePreview preview;
    preview.previewId = status.id;
    preview.filePath = status.file.getFullPathName().toStdString();
    preview.positionSeconds = rounded (status.positionSeconds);
    preview.lengthSeconds = rounded (status.lengthSeconds);
    preview.volumeDb = status.volumeDb;
    return preview;
}

[[noreturn]] void failToStart (samples::PreviewPlayer::StartProblem problem, const juce::File& file)
{
    using Problem = samples::PreviewPlayer::StartProblem;
    const auto path = file.getFullPathName().toStdString();
    switch (problem)
    {
    case Problem::noDevice:
        throw CommandFailure (ErrorCode::notSupported, "No audio device is open, so nothing can be heard",
                              nlohmann::json{{"reason", "no_audio_device"}});
    case Problem::tooSlow:
        throw CommandFailure (ErrorCode::ioError, "The file did not open in time; its drive may not answer: " + path,
                              nlohmann::json{{"path", path}});
    case Problem::tooMany:
        throw CommandFailure (ErrorCode::limitExceeded,
                              "Too many files are still being opened; their drive may not answer",
                              nlohmann::json{{"path", path}});
    case Problem::givenUp:
        break;
    }
    throw CommandFailure (ErrorCode::ioError, "The engine is shutting down", nlohmann::json{{"path", path}});
}

double roundPeak (float value)
{
    return std::round (static_cast<double> (value) * 1.0e6) / 1.0e6 + 0.0; // + 0.0: no -0
}

CommandFailure notStored()
{
    return CommandFailure (ErrorCode::ioError, "Cannot store the sample folders in the engine settings");
}
} // namespace

void registerSampleCommands (CommandDispatcher& dispatcher)
{
    dispatcher.registerHandler<sc::SamplesGetFolders> (
        [] (CommandContext& context, const schema::SamplesGetFoldersParams&)
        { return context.sampleLibrary().folders(); }, ProjectRequirement::none);

    dispatcher.registerHandler<sc::SamplesAddFolder> (
        [] (CommandContext& context, const schema::SamplesAddFolderParams& params)
        {
            auto& library = context.sampleLibrary();
            const auto folder = requireAbsolutePath (params.path, "params.path");
#if !JUCE_WINDOWS // a Windows drive ("D:\") may hold nothing but samples
            if (folder.getParentDirectory() == folder)
                throw invalidPath ("params.path", "must not be the root of the file system");
#endif
            if (!library.hasFolder (folder))
            {
                if (library.numFolders() >= samples::maxSampleFolders)
                    throw CommandFailure (ErrorCode::limitExceeded, "At most " +
                                                                        std::to_string (samples::maxSampleFolders) +
                                                                        " sample folders can be added");
                if (!library.add (folder))
                    throw notStored();
            }
            return library.folders();
        },
        ProjectRequirement::none);

    dispatcher.registerHandler<sc::SamplesRemoveFolder> (
        [] (CommandContext& context, const schema::SamplesRemoveFolderParams& params)
        {
            const auto folder = sampleFolder (context, params.path);
            if (!context.sampleLibrary().remove (folder))
                throw notStored();
            return context.sampleLibrary().folders();
        },
        ProjectRequirement::none);

    dispatcher.registerHandler<sc::SamplesRescan> (
        [] (CommandContext& context, const schema::SamplesRescanParams& params)
        {
            std::optional<juce::File> folder;
            if (params.path)
                folder = sampleFolder (context, *params.path);
            context.sampleLibrary().rescan (folder);
            return context.sampleLibrary().folders();
        },
        ProjectRequirement::none);

    dispatcher.registerHandler<sc::SamplesListSubfolders> (
        [] (CommandContext& context, const schema::SamplesListSubfoldersParams& params)
        { return context.sampleLibrary().subfolders (insideSampleFolders (context, params.path, "params.path")); },
        ProjectRequirement::none);

    dispatcher.registerHandler<sc::SamplesSearch> (
        [] (CommandContext& context, const schema::SamplesSearchParams& params)
        {
            samples::SampleLibrary::Query query;
            query.text = params.query.value_or (std::string());
            if (params.folder)
                query.folder = insideSampleFolders (context, *params.folder, "params.folder");
            query.recursive = params.recursive.value_or (true);
            // The schema bounds both (offset >= 0, limit 1..500).
            if (params.offset)
                query.offset = static_cast<std::size_t> (*params.offset);
            if (params.limit)
                query.limit = static_cast<std::size_t> (*params.limit);
            return context.sampleLibrary().search (query);
        },
        ProjectRequirement::none);

    // T-149: files outside the project.
    dispatcher.registerHandler<sc::SamplesStartPreview> (
        [] (CommandContext& context, const schema::SamplesStartPreviewParams& params)
        {
            const auto request = requireReadableFile (context, params.filePath);
            const auto started = context.previewPlayer().start (
                request.file, context.caller(), params.volumeDb.value_or (0.0),
                [request] { return samples::openAudioFile (request); }, [&context] { return context.letOthersRun(); });
            if (const auto* failure = std::get_if<samples::ReadFailure> (&started))
                failToRead (*failure, request.file);
            if (const auto* problem = std::get_if<samples::PreviewPlayer::StartProblem> (&started))
                failToStart (*problem, request.file);
            return toSchema (std::get<samples::PreviewPlayer::Status> (started));
        },
        ProjectRequirement::none);

    dispatcher.registerHandler<sc::SamplesStopPreview> (
        [] (CommandContext& context, const schema::SamplesStopPreviewParams& params)
        { return schema::SamplesStopPreviewResult{context.previewPlayer().stop (params.previewId)}; },
        ProjectRequirement::none);

    dispatcher.registerHandler<sc::SamplesGetPreview> (
        [] (CommandContext& context, const schema::SamplesGetPreviewParams&)
        {
            schema::SamplesGetPreviewResult result;
            if (const auto status = context.previewPlayer().current())
                result.preview = toSchema (*status);
            return result;
        },
        ProjectRequirement::none);

    dispatcher.registerHandler<sc::SamplesSetPreviewVolume> (
        [] (CommandContext& context, const schema::SamplesSetPreviewVolumeParams& params)
        {
            schema::SamplesSetPreviewVolumeResult result;
            (void)context.previewPlayer().setVolume (params.volumeDb);
            if (const auto status = context.previewPlayer().current())
                result.preview = toSchema (*status);
            return result;
        },
        ProjectRequirement::none);

    dispatcher.registerHandler<sc::SamplesGetPeaks> (
        [] (CommandContext& context, const schema::SamplesGetPeaksParams& params)
        {
            using Outcome = std::variant<samples::FilePeaks, samples::ReadFailure>;
            const auto request = requireReadableFile (context, params.filePath);
            const auto points = params.points.value_or (defaultPeakPoints); // the schema bounds it
            const auto outcome = readWithLimit<Outcome> (
                context, peaksLimit, [request, points] (const std::atomic<bool>& cancel)
                { return samples::readFilePeaks (request, static_cast<int> (points), cancel); });
            if (!outcome)
                failToRead ({samples::ReadFailure::Kind::ioError,
                             "Reading the audio file takes too long: " + request.file.getFullPathName().toStdString()},
                            request.file);
            if (const auto* failure = std::get_if<samples::ReadFailure> (&*outcome))
                failToRead (*failure, request.file);

            const auto& peaks = std::get<samples::FilePeaks> (*outcome);
            schema::SamplesGetPeaksResult result;
            result.lengthSeconds = peaks.lengthSeconds;
            result.points = points;
            for (std::size_t channel = 0; channel < peaks.minima.size(); ++channel)
            {
                schema::PeakChannel values;
                for (const auto value : peaks.minima[channel])
                    values.min.push_back (roundPeak (value));
                for (const auto value : peaks.maxima[channel])
                    values.max.push_back (roundPeak (value));
                result.channels.push_back (std::move (values));
            }
            return result;
        },
        ProjectRequirement::none);
}
} // namespace vibe::commands
