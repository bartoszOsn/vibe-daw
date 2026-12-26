#include "AnalysisCommandSupport.h"
#include "AnalysisCommands.h"

#include "vibe/Paths.h"
#include "vibe/analysis/AnalysisOutputs.h"
#include "vibe/analysis/MaskingRender.h"
#include "vibe/commands/CommandDispatcher.h"
#include "vibe/model/Mixer.h"
#include "vibe/model/Tracks.h"

#include <algorithm>
#include <cmath>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace vibe::commands
{
namespace
{
using analysis_support::invalidParam;

constexpr double shortestRangeSeconds = 1.0;
/** 32 tracks are 496 pairs. */
constexpr std::size_t mostTracks = 32;
constexpr std::size_t defaultMaxFindings = 10;

/** A track or group that takes part. Copied from the project, which may change during the render. */
struct Candidate
{
    std::string id;
    std::string name;
    std::vector<std::string> groups; ///< the groups around it
};

struct Selection
{
    std::vector<Candidate> candidates;
    std::vector<schema::MaskingSkippedTrack> skipped;
    std::optional<std::string> against; ///< only pairs with this one
};

std::string idOf (const tracktion::Track& track)
{
    return track.itemID.toString().toStdString();
}

std::vector<std::string> groupsAround (const tracktion::Track& track)
{
    std::vector<std::string> ids;
    for (const auto* group = model::parentGroup (track); group != nullptr; group = model::parentGroup (*group))
        ids.push_back (idOf (*group));
    return ids;
}

bool isHeard (const tracktion::Track& track)
{
    for (const auto* channel = &track; channel != nullptr; channel = model::parentGroup (*channel))
        if (model::isTrackMuted (*channel))
            return false;
    return true;
}

bool hasClips (tracktion::Track& track)
{
    const auto contents = model::trackWithContents (track);
    return std::any_of (contents.begin(), contents.end(),
                        [] (tracktion::Track* inside)
                        {
                            const auto* audioTrack = dynamic_cast<tracktion::AudioTrack*> (inside);
                            return audioTrack != nullptr && !audioTrack->getClips().isEmpty();
                        });
}

bool isIn (const std::vector<std::string>& ids, const std::string& id)
{
    return std::find (ids.begin(), ids.end(), id) != ids.end();
}

Selection selectTracks (tracktion::Edit& edit, const std::optional<std::vector<std::string>>& trackIds)
{
    Selection selection;
    std::vector<tracktion::Track*> tracks;
    if (trackIds)
    {
        if (trackIds->empty())
            throw invalidParam ("params.trackIds", "must list at least one track id (omit it for all tracks)");
        for (std::size_t i = 0; i < trackIds->size(); ++i)
        {
            const auto& id = (*trackIds)[i];
            const auto path = "params.trackIds[" + std::to_string (i) + "]";
            auto* track = model::findTrack (edit, id);
            if (track == nullptr)
                throw invalidParam (path, "no track has the id \"" + id + "\" (see project.get)");
            if (model::trackKind (*track) == schema::TrackKind::return_)
                throw invalidParam (path, "is a return track; it only has the sound of the tracks that send to it, so "
                                          "compare those");
            if (std::find (tracks.begin(), tracks.end(), track) == tracks.end())
                tracks.push_back (track);
        }
    }
    if (tracks.size() == 1)
        selection.against = idOf (*tracks.front());
    if (tracks.size() < 2)
        for (auto* track : model::displayTracks (edit))
            if (!model::isGroup (*track) && model::trackKind (*track) != schema::TrackKind::return_ &&
                (tracks.empty() || track != tracks.front()) &&
                !(selection.against && isIn (groupsAround (*track), *selection.against)))
                tracks.push_back (track);

    for (auto* track : tracks)
    {
        if (!isHeard (*track))
            selection.skipped.push_back ({idOf (*track), schema::MaskingSkipReason::muted});
        else if (!hasClips (*track))
            selection.skipped.push_back ({idOf (*track), schema::MaskingSkipReason::silent});
        else
            selection.candidates.push_back ({idOf (*track), track->getName().toStdString(), groupsAround (*track)});
    }
    if (selection.candidates.size() > mostTracks)
        throw invalidParam (
            "params.trackIds",
            std::to_string (selection.candidates.size()) + " tracks are too many, at most " +
                std::to_string (mostTracks) +
                " can be compared at once; list the tracks or groups to compare (a group counts as one)");
    return selection;
}

/** A bar, or the part of it that is in the range. */
struct Bar
{
    int number = 1; ///< 1 = the first bar of the song
    double startBeat = 0.0;
    double endBeat = 0.0;
    double endSeconds = 0.0;
};

std::vector<Bar> barsIn (tracktion::Edit& edit, double startBeat, double endBeat)
{
    const auto& tempo = edit.tempoSequence;
    constexpr double tolerance = 1.0e-4; // beats
    const auto beatOfBar = [&tempo] (int bar)
    { return tempo.toBeats (tempo.toTime (tracktion::tempo::BarsAndBeats{bar, {}, 0})).inBeats(); };

    std::vector<Bar> bars;
    auto bar = tempo.toBarsAndBeats (tempo.toTime (tracktion::BeatPosition::fromBeats (startBeat + tolerance))).bars;
    for (auto beat = startBeat; beat < endBeat - tolerance; ++bar)
    {
        auto next = beatOfBar (bar + 1);
        if (next > endBeat - tolerance)
            next = endBeat;
        if (next <= beat)
            continue;
        bars.push_back ({bar + 1, beat, next, tempo.toTime (tracktion::BeatPosition::fromBeats (next)).inSeconds()});
        beat = next;
    }
    return bars;
}

/** The frames whose centre is in each bar. */
std::vector<analysis::MaskingSegment> segmentsOf (const std::vector<Bar>& bars, double startSeconds,
                                                  double secondsPerFrame, std::size_t frames)
{
    std::vector<analysis::MaskingSegment> segments;
    std::size_t first = 0;
    for (const auto& bar : bars)
    {
        const auto end =
            std::min (frames, static_cast<std::size_t> (std::max (
                                  0.0, std::ceil ((bar.endSeconds - startSeconds) / secondsPerFrame - 1.0e-6))));
        segments.push_back ({first, std::max (first, end)});
        first = segments.back().endFrame;
    }
    return segments;
}

/** To 1 / `parts`; written so that the JSON has no 0.30000000000000004. */
double roundTo (double value, double parts)
{
    return std::round (value * parts) / parts;
}

double shownFrequency (double hz)
{
    return roundTo (hz, hz < 100.0 ? 1.0 : hz < 1000.0 ? 0.2 : 0.02);
}

/** "bars 3-4, 7 and 9-12"; of many only the first ones. */
std::string barsText (const std::vector<std::pair<int, int>>& runs)
{
    constexpr std::size_t most = 4;
    std::string text = runs.size() == 1 && runs.front().first == runs.front().second ? "bar " : "bars ";
    for (std::size_t i = 0; i < std::min (most, runs.size()); ++i)
    {
        if (i > 0)
            text += i + 1 == runs.size() ? " and " : ", ";
        text += std::to_string (runs[i].first);
        if (runs[i].second != runs[i].first)
            text += "-" + std::to_string (runs[i].second);
    }
    if (runs.size() > most)
        text += " and " + std::to_string (runs.size() - most) + " more places";
    return text;
}

schema::MaskingFinding toSchema (const analysis::MaskingArea& area, const Candidate& a, const Candidate& b,
                                 const std::vector<Bar>& bars)
{
    const bool aIsHidden = area.differenceDb < 0.0;
    const auto& hidden = aIsHidden ? a : b;
    const auto& louder = aIsHidden ? b : a;

    schema::MaskingFinding finding;
    finding.hiddenTrackId = hidden.id;
    finding.maskingTrackId = louder.id;
    finding.lowHz = shownFrequency (area.lowHz);
    finding.highHz = shownFrequency (area.highHz);
    finding.strength = roundTo (area.strength, 100.0);
    finding.levelDifferenceDb = roundTo (std::abs (area.differenceDb), 10.0);
    finding.hiddenShare = roundTo (area.hiddenShare, 100.0);

    std::vector<std::pair<int, int>> runs;
    std::optional<std::size_t> previous;
    for (const auto index : area.segments)
    {
        const auto& bar = bars[index];
        if (previous && *previous + 1 == index)
        {
            finding.ranges.back().end = bar.endBeat;
            runs.back().second = bar.number;
        }
        else
        {
            finding.ranges.push_back ({bar.startBeat, bar.endBeat});
            runs.emplace_back (bar.number, bar.number);
        }
        previous = index;
    }
    finding.description =
        analysis::describeMasking ({hidden.name, louder.name, finding.lowHz, finding.highHz, finding.strength,
                                    finding.levelDifferenceDb, area.hiddenShare, barsText (runs)});
    return finding;
}

std::string summary (const std::vector<schema::MaskingFinding>& findings, std::size_t total, std::size_t compared)
{
    if (compared < 2)
        return "Nothing to compare: fewer than two of the tracks sound in this range (see skippedTracks).";
    if (total == 0)
        return "No masking found among the " + std::to_string (compared) +
               " compared tracks: in no band do two of them stay at a similar level for a bar or more. No EQ cut is "
               "needed for this reason. This does not check whether a track is too quiet as a whole.";
    auto text = total == 1 ? std::string ("1 place") : std::to_string (total) + " places";
    text += " where tracks hide each other. Most important: " + findings.front().description;
    text += " Leave it if the two should blend, for example layers or doubled parts.";
    if (total > 1)
        text += " Fix one at a time and check again, as one cut can solve several.";
    return text;
}

schema::MaskingProfile toSchema (const analysis::MaskingProfile& profile, const Candidate& a, const Candidate& b)
{
    const auto rounded = [] (const std::vector<double>& values, double parts)
    {
        std::vector<double> result;
        for (const auto value : values)
            result.push_back (roundTo (value, parts));
        return result;
    };
    schema::MaskingProfile result;
    result.frequencies = analysis::LiveSpectrum::frequencies();
    result.overlap = rounded (profile.overlap, 100.0);
    result.levels = {{a.id, rounded (profile.levelsA, 10.0)}, {b.id, rounded (profile.levelsB, 10.0)}};
    return result;
}

struct Pair
{
    std::size_t a = 0;
    std::size_t b = 0;
    analysis::MaskingArea area;
};
} // namespace

void registerMaskingCommand (CommandDispatcher& dispatcher)
{
    dispatcher.registerBackgroundHandler<schema::commands::AnalysisMasking> (
        [] (CommandContext& context, const schema::AnalysisMaskingParams& params)
        {
            auto& project = context.requireProject();
            auto& edit = project.edit();
            const auto range = analysis_support::analysisRange (edit, params.start, params.end);
            const auto seconds = [&edit] (double beat)
            { return edit.tempoSequence.toTime (tracktion::BeatPosition::fromBeats (beat)).inSeconds(); };
            const auto startSeconds = seconds (range.start);
            const auto endSeconds = seconds (range.end);
            if (endSeconds - startSeconds < shortestRangeSeconds)
                throw invalidParam ("params.end", "the range is shorter than 1 s, too short to compare tracks");
            auto selection = selectTracks (edit, params.trackIds);
            const bool perFrequency = params.perFrequency.value_or (false);
            const auto isPair =
                params.trackIds && !selection.against && selection.candidates.size() + selection.skipped.size() == 2;
            if (perFrequency && !isPair)
                throw invalidParam ("params.perFrequency", "needs exactly two different trackIds");
            auto bars = barsIn (edit, range.start, range.end);

            std::shared_ptr<analysis::MaskingRender> render;
            if (selection.candidates.size() > 1)
            {
                auto& outputs = context.analysisOutputs();
                std::vector<std::string> ids;
                for (const auto& candidate : selection.candidates)
                    ids.push_back (candidate.id);
                render = std::make_shared<analysis::MaskingRender> (
                    project, ids, startSeconds, endSeconds, analysis_support::analyzeSampleRate,
                    outputs.ensureFolder() ? outputs.folder() : vibe::temporaryDirectory(),
                    [&context] { (void)context.letOthersRun(); });
                if (render->problem())
                    analysis_support::requireRendered (*render->problem());
            }

            return [render, selection = std::move (selection), bars = std::move (bars), range, startSeconds,
                    perFrequency, maxFindings = params.maxFindings] (const TaskControl& control)
            {
                std::vector<analysis::MaskingTrack> tracks;
                std::vector<analysis::MaskingSegment> segments;
                double secondsPerFrame = 0.0;
                if (render != nullptr)
                {
                    std::optional<analysis::AnalysisRenderResult> failure;
                    tracks = render->run (control, failure);
                    if (failure)
                        analysis_support::requireRendered (*failure);
                    secondsPerFrame = render->secondsPerFrame();
                    segments = segmentsOf (bars, startSeconds, secondsPerFrame, tracks.front().frames());
                }

                schema::AnalysisMaskingResult result;
                result.start = range.start;
                result.end = range.end;
                result.skippedTracks = selection.skipped;
                const auto& candidates = selection.candidates;
                for (std::size_t i = 0; i < candidates.size(); ++i)
                    if (tracks.empty() || tracks[i].isSilent())
                        result.skippedTracks.push_back ({candidates[i].id, schema::MaskingSkipReason::silent});
                    else
                        result.comparedTrackIds.push_back (candidates[i].id);

                std::vector<Pair> pairs;
                for (std::size_t a = 0; a < tracks.size(); ++a)
                    for (auto b = a + 1; b < tracks.size(); ++b)
                    {
                        control.throwIfCancelled();
                        if (tracks[a].isSilent() || tracks[b].isSilent() ||
                            (selection.against && candidates[a].id != *selection.against &&
                             candidates[b].id != *selection.against) ||
                            isIn (candidates[a].groups, candidates[b].id) ||
                            isIn (candidates[b].groups, candidates[a].id))
                            continue; // a track is part of the sound of its group
                        for (auto& area : analysis::findMasking (tracks[a], tracks[b], segments, secondsPerFrame))
                            pairs.push_back ({a, b, std::move (area)});
                    }
                std::stable_sort (pairs.begin(), pairs.end(),
                                  [] (const Pair& x, const Pair& y) { return x.area.importance > y.area.importance; });

                const auto shown =
                    std::min (pairs.size(), maxFindings ? static_cast<std::size_t> (*maxFindings) : defaultMaxFindings);
                for (std::size_t i = 0; i < shown; ++i)
                    result.findings.push_back (
                        toSchema (pairs[i].area, candidates[pairs[i].a], candidates[pairs[i].b], bars));
                if (shown < pairs.size())
                    result.omittedFindings = static_cast<std::int64_t> (pairs.size() - shown);
                result.description = summary (result.findings, pairs.size(), result.comparedTrackIds.size());
                if (perFrequency && tracks.size() == 2)
                    result.profile =
                        toSchema (analysis::maskingProfile (tracks[0], tracks[1]), candidates[0], candidates[1]);
                return result;
            };
        });
}
} // namespace vibe::commands
