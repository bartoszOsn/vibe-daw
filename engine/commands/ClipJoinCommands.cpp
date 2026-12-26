#include "ClipJoinCommands.h"

#include "ClipCommandSupport.h"
#include "StretchSupport.h"

#include "vibe/analysis/OfflineRender.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/AudioFiles.h"
#include "vibe/model/ClipJoin.h"
#include "vibe/model/ClipWarp.h"
#include "vibe/model/Clips.h"
#include "vibe/model/Master.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace vibe::commands
{
namespace
{
namespace sc = vibe::schema::commands;
namespace IDs = tracktion::IDs;
using namespace clip_support;

/** Longest render of a join: 30 minutes at 48 kHz (docs/decisions/T-121.md). */
constexpr std::int64_t maxJoinedSamples = std::int64_t{30} * 60 * 48000;

CommandFailure ioFailure (const std::string& message, const juce::File& file)
{
    return CommandFailure (ErrorCode::ioError, "Cannot join the clips: " + message,
                           nlohmann::json{{"path", file.getFullPathName().toStdString()}});
}

/** The clips of params.clipIds in song order, checked: at least two, on one track, with no other clip between them. */
std::vector<tracktion::Clip::Ptr> requireClipsToJoin (tracktion::Edit& edit, const std::vector<std::string>& ids)
{
    std::vector<tracktion::Clip::Ptr> clips;
    tracktion::AudioTrack* track = nullptr;
    for (std::size_t i = 0; i < ids.size(); ++i)
    {
        auto& clip = requireAnyClip (edit, ids[i]);
        auto& trackOfClip = requireTrackOf (clip);
        if (track == nullptr)
            track = &trackOfClip;
        const bool sameKind = clips.empty() || clip.isMidi() == clips.front()->isMidi();
        if (&trackOfClip != track || !sameKind)
            throw invalidParam ("params.clipIds[" + std::to_string (i) + "]",
                                "clip \"" + ids[i] + "\" is " +
                                    (sameKind ? "on another track" : "of another kind (MIDI or audio)") +
                                    " than the clips before it");
        if (std::find (clips.begin(), clips.end(), &clip) == clips.end())
            clips.emplace_back (&clip);
    }
    if (clips.size() < 2)
        throw invalidParam ("params.clipIds", "must name at least two different clips");

    clips = model::inSongOrder (std::move (clips));
    const auto start = model::clipSpan (*clips.front()).start;
    auto end = start;
    for (const auto& clip : clips)
        end = std::max (end, model::clipSpan (*clip).end);
    for (auto* const other : track->getClips())
    {
        if (std::find (clips.begin(), clips.end(), other) != clips.end())
            continue;
        const auto span = model::clipSpan (*other);
        if (span.start < end - model::clipOverlapTolerance && start < span.end - model::clipOverlapTolerance)
            throw overlapFailure ("The joined clip", *track, *other);
    }
    return clips;
}

/** An Edit with only these clips, each at its place, as they sound without the track. */
std::unique_ptr<tracktion::Edit> editWith (const std::vector<tracktion::Clip::Ptr>& clips)
{
    auto& project = clips.front()->edit;
    juce::ValueTree state (project.state.getType());
    state.copyPropertiesFrom (project.state, nullptr);
    state.appendChild (project.state.getChildWithName (IDs::TEMPOSEQUENCE).createCopy(), nullptr);
    juce::ValueTree track (IDs::TRACK);
    track.setProperty (IDs::id, model::trackOf (*clips.front())->itemID, nullptr);
    for (const auto& clip : clips)
    {
        auto copy = clip->state.createCopy();
        copy.setProperty (IDs::mute, false, nullptr);
        track.appendChild (copy, nullptr);
    }
    state.appendChild (track, nullptr);

    tracktion::Edit::Options options{project.engine, state, tracktion::ProjectItemID::createNewID (0)};
    options.role = tracktion::Edit::forRendering;
    options.editFileRetriever = project.editFileRetriever; // relative audio paths resolve as in the project
    options.numAudioTracks = 0;
    options.defaultMasterVolumedB = model::newProjectMasterVolumeDb;
    auto edit = tracktion::Edit::createEdit (std::move (options));
    if (edit == nullptr)
        throw std::runtime_error ("Tracktion did not create the Edit to render");
    return edit;
}

/** The part of the song that is rendered: whole samples, so that the file plays back sample by sample. */
struct RenderPart
{
    double sampleRate = 0.0;
    std::int64_t start = 0, end = 0;
    tracktion::TimeDuration offset; ///< of the clip start in the file, less than a sample

    [[nodiscard]] std::int64_t length() const noexcept { return end - start; }
    [[nodiscard]] tracktion::TimeRange time() const
    {
        return {tracktion::TimePosition::fromSeconds (static_cast<double> (start) / sampleRate),
                tracktion::TimePosition::fromSeconds (static_cast<double> (end) / sampleRate)};
    }
};

RenderPart partToRender (tracktion::TimeRange range, double sampleRate)
{
    constexpr double tolerance = 1.0e-3; // of a sample: positions computed from beats are not exact
    RenderPart part;
    part.sampleRate = sampleRate;
    const auto start = range.getStart().inSeconds() * sampleRate;
    part.start = static_cast<std::int64_t> (std::floor (start + tolerance));
    part.end = std::max (part.start + 1,
                         static_cast<std::int64_t> (std::ceil (range.getEnd().inSeconds() * sampleRate - tolerance)));
    if (const auto offset = start - static_cast<double> (part.start); offset > tolerance)
        part.offset = tracktion::TimeDuration::fromSeconds (offset / sampleRate);
    return part;
}

/** Renders what the clips play into a new file of the project and returns it with the part it holds. */
std::pair<model::StoredAudioFile, RenderPart> renderClips (CommandContext& context,
                                                           const std::vector<tracktion::Clip::Ptr>& clips)
{
    auto& project = context.requireProject();
    const bool allMuted = model::areAllMuted (clips);
    std::vector<tracktion::Clip::Ptr> heard;
    double sampleRate = 0.0;
    for (const auto& clip : clips)
    {
        if (clip->isMuted() && !allMuted)
            continue;
        const auto file = dynamic_cast<tracktion::WaveAudioClip&> (*clip).getOriginalFile();
        const auto rate = tracktion::AudioFile (project.edit().engine, file).getSampleRate();
        if (!file.existsAsFile() || !(rate > 0.0)) // the join would make its silence permanent
            throw ioFailure ("the audio file of clip \"" + clip->itemID.toString().toStdString() +
                                 "\" is missing or not readable",
                             file);
        sampleRate = std::max (sampleRate, rate);
        heard.push_back (clip);
    }

    const auto part = partToRender (model::joinedRange (clips), juce::jlimit (8000.0, 384000.0, sampleRate));
    if (part.length() > maxJoinedSamples)
    {
        const auto minutes = static_cast<int> (static_cast<double> (maxJoinedSamples) / part.sampleRate / 60.0);
        throw CommandFailure (ErrorCode::limitExceeded,
                              "The joined clip would need a new audio file of more than " + std::to_string (minutes) +
                                  " minutes, the most for its sample rate; join fewer clips at once",
                              nlohmann::json{{"what", "minutes"}, {"limit", minutes}});
    }

    const auto folder = project.audioRoot().getChildFile ("audio");
    const auto file = folder.getChildFile ("join-" + juce::Uuid().toString() + ".wav");
    if (const auto created = folder.createDirectory(); created.failed())
        throw ioFailure (created.getErrorMessage().toStdString(), folder);
    if (const auto needed = part.length() * 2 * static_cast<std::int64_t> (sizeof (float));
        folder.getBytesFreeOnVolume() < needed + needed / 10)
        throw ioFailure ("there is not enough free disk space for " + std::to_string (needed / 1000000 + 1) + " MB",
                         folder);
    const juce::ScopeGuard deleteFile{[&] { file.deleteFile(); }}; // the store has moved it by then

    {
        const auto edit = editWith (heard);
        // Stretched copies are waited for in the RPC server's queue if they were known there, never twice.
        const bool hasWaited = context.expectedProjectGeneration().has_value();
        const model::WarpedAudioHold stretched (
            *edit, std::nullopt,
            hasWaited ? std::function<bool()>() : [&context] { return context.serveWhileWaiting(); });
        failIfStretching (stretched.pending());
        if (!stretched.error().empty())
            throw ioFailure ("cannot make the audio of a warped or pitched clip: " + stretched.error(), file);

        RenderOptions options;
        options.sampleRate = part.sampleRate;
        options.bitDepth = 32;
        options.useMasterPlugins = false;
        OfflineRender render;
        RenderResult result;
        context.runTask ([&] (const TaskControl& control)
                         { result = render.run (*edit, part.time(), file, options, control); });
        if (!result.ok)
            throw ioFailure (result.error, file);
        if (result.numSamples != part.length()) // e.g. the disk is full: JUCE's writer does not tell
            throw ioFailure ("the rendered audio could not be written completely", file);
    }

    auto stored = model::storeRecordedAudioFile (project, file, [&context] (const std::function<void()>& work)
                                                 { context.runInBackground (work); });
    if (const auto* problem = std::get_if<model::AudioFileFailure> (&stored))
        throw ioFailure (problem->message, juce::File (toJuceString (problem->path)));
    return {std::get<model::StoredAudioFile> (stored), part};
}
} // namespace

void registerClipJoinCommands (CommandDispatcher& dispatcher)
{
    dispatcher.registerHandler<sc::ClipJoin> (
        [] (CommandContext& context, const schema::ClipJoinParams& params)
        {
            auto& edit = context.requireProject().edit();
            const auto clips = requireClipsToJoin (edit, params.clipIds);

            tracktion::Clip::Ptr joined;
            if (clips.front()->isMidi())
            {
                const auto notes = model::joinedNotes (clips);
                if (!notes)
                    throw CommandFailure (ErrorCode::limitExceeded,
                                          "The joined clip would have more than " +
                                              std::to_string (model::maxJoinedNotes) +
                                              " notes, with the repeats of loops written out; join fewer clips at once",
                                          nlohmann::json{{"what", "notes"}, {"limit", model::maxJoinedNotes}});
                joined = model::replaceWithMidiClip (clips, *notes);
            }
            else if (model::isSeamless (clips))
                joined = model::replaceWithLongerClip (clips);
            else
            {
                // Nothing changes the project meanwhile: others only read or stop playback.
                const auto [stored, part] = renderClips (context, clips);
                joined = model::replaceWithRenderedClip (clips, stored, part.offset);
            }
            if (joined == nullptr)
                throw std::runtime_error ("Tracktion did not create the joined clip");
            return schema::ClipJoinResult{model::toSchemaClip (*joined)};
        });
}
} // namespace vibe::commands
