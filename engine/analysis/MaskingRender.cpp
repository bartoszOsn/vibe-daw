#include "vibe/analysis/MaskingRender.h"

#include "vibe/analysis/RenderCopy.h"
#include "vibe/analysis/SpectrumStats.h"
#include "vibe/audio/TrackFader.h"
#include "vibe/model/Mixer.h"
#include "vibe/model/Project.h"
#include "vibe/model/Tracks.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <span>
#include <utility>

namespace vibe::analysis
{
namespace
{
constexpr auto numBins = static_cast<std::size_t> (LiveSpectrum::numBins);
/** The effect of a group on a track is taken as at most this much. More comes from a tail of what played before. */
constexpr float largestGroupGainDb = 24.0f;
/** Rendered before the range, as for analysis.analyze: tails of earlier notes. */
constexpr double contextSeconds = analysisContextBeforeSeconds;

double powerOf (float db)
{
    return std::pow (10.0, static_cast<double> (db) / 10.0);
}
} // namespace

/** Measures the spectrum of what passes one fader, frame by frame. */
class MaskingRender::Tap final : public audio::RenderTap
{
public:
    Tap (double startSeconds, double endSeconds, double sampleRate)
        : rate (sampleRate)
        , spectrum (sampleRate)
        , size (static_cast<std::size_t> (spectrum.fftSize()))
        , hop (size / 2)
        , firstSample (std::llround (startSeconds * rate) - static_cast<std::int64_t> (size / 2))
        , wantedFrames (
              static_cast<std::size_t> (std::ceil ((endSeconds - startSeconds) * rate / static_cast<double> (hop))))
        , position (firstSample)
        , left (size, 0.0f)
        , right (size, 0.0f)
    {
        levels.reserve (wantedFrames * numBins);
    }

    void process (const float* leftIn, const float* rightIn, int numSamples, double startSeconds) override
    {
        auto blockStart = static_cast<std::int64_t> (std::llround (startSeconds * rate));
        if (std::abs (blockStart - position) <= 1)
            blockStart = position; // rounding
        auto count = static_cast<std::int64_t> (numSamples);
        if (blockStart < position)
        {
            const auto skip = std::min (count, position - blockStart);
            leftIn += skip;
            rightIn += skip;
            count -= skip;
        }
        else
        {
            append (nullptr, nullptr, blockStart - position);
        }
        append (leftIn, rightIn, count);
    }

    /** After the render: fills up with silence and hands over the levels. */
    [[nodiscard]] std::vector<float> finish()
    {
        while (frames() < wantedFrames)
            append (nullptr, nullptr, static_cast<std::int64_t> (hop));
        return std::exchange (levels, {});
    }

private:
    [[nodiscard]] std::size_t frames() const noexcept { return levels.size() / numBins; }

    /** nullptr = silence. */
    void append (const float* leftIn, const float* rightIn, std::int64_t count)
    {
        while (count > 0 && frames() < wantedFrames)
        {
            const auto part = std::min (static_cast<std::size_t> (count), size - filled);
            if (leftIn != nullptr)
            {
                std::copy_n (leftIn, part, left.data() + filled);
                std::copy_n (rightIn, part, right.data() + filled);
                leftIn += part;
                rightIn += part;
            }
            else
            {
                std::fill_n (left.data() + filled, part, 0.0f);
                std::fill_n (right.data() + filled, part, 0.0f);
            }
            filled += part;
            position += static_cast<std::int64_t> (part);
            count -= static_cast<std::int64_t> (part);
            if (filled < size)
                continue;
            const auto row = maskingLevels (spectrum.measure (left, right));
            levels.insert (levels.end(), row.begin(), row.end());
            std::copy (left.begin() + static_cast<std::ptrdiff_t> (hop), left.end(), left.begin());
            std::copy (right.begin() + static_cast<std::ptrdiff_t> (hop), right.end(), right.begin());
            filled = size - hop;
        }
    }

    const double rate;
    LiveSpectrum spectrum;
    const std::size_t size;
    const std::size_t hop;
    const std::int64_t firstSample;
    const std::size_t wantedFrames;
    std::int64_t position; ///< song sample that comes next
    std::size_t filled = 0;
    std::vector<float> left;
    std::vector<float> right;
    std::vector<float> levels;
};

struct MaskingRender::Channel
{
    std::string id;
    std::string groupId; ///< empty: none
    bool isGroup = false;
    std::unique_ptr<Tap> tap;
    std::vector<float> levels;
};

MaskingRender::MaskingRender (model::Project& project, const std::vector<std::string>& trackIds, double startSeconds,
                              double endSeconds, double sampleRate, const juce::File& scratchFolder,
                              const std::function<void()>& betweenSteps)
    : start (startSeconds)
    , end (endSeconds)
    , rate (sampleRate)
    , folder (scratchFolder)
    , requested (trackIds)
{
    JUCE_ASSERT_MESSAGE_THREAD
    auto& edit = project.edit();
    std::vector<std::string> rendered; // the outermost groups, so that everything plays through its groups
    const auto isListed = [] (const auto& ids, const std::string& id)
    { return std::find (ids.begin(), ids.end(), id) != ids.end(); };
    for (const auto& id : requested)
    {
        auto* outermost = model::findTrack (edit, id);
        while (auto* group = model::parentGroup (*outermost))
            outermost = group;
        const auto outermostId = outermost->itemID.toString().toStdString();
        if (isListed (rendered, outermostId))
            continue;
        rendered.push_back (outermostId);
        for (auto* track : model::trackWithContents (*outermost))
        {
            // A muted track is not in the sum of its group, nor is what plays in a muted group.
            bool muted = false;
            for (auto* channel = track; channel != nullptr && !muted; channel = model::parentGroup (*channel))
                muted = model::isTrackMuted (*channel);
            if (muted)
                continue;
            Channel channel;
            channel.id = track->itemID.toString().toStdString();
            if (const auto* group = model::parentGroup (*track))
                channel.groupId = group->itemID.toString().toStdString();
            channel.isGroup = model::isGroup (*track);
            channel.tap = std::make_unique<Tap> (start, end, rate);
            channels.push_back (std::move (channel));
        }
    }

    copy = std::make_unique<RenderCopy> (project, rendered, betweenSteps);
    if (const auto& stretched = copy->warpedAudio(); !stretched.error().empty())
    {
        AnalysisRenderResult result;
        result.error = stretched.pending() ? AnalysisRenderError::stretching : AnalysisRenderError::renderFailed;
        result.message = "Cannot make the audio of a warped or pitched clip: " + stretched.error();
        result.pendingStretch = stretched.pending();
        refused = std::move (result);
    }
}

MaskingRender::~MaskingRender() = default;

double MaskingRender::secondsPerFrame() const noexcept
{
    return static_cast<double> (spectrumFftSize (rate)) / 2.0 / rate;
}

std::vector<MaskingTrack> MaskingRender::run (const TaskControl& control, std::optional<AnalysisRenderResult>& failure)
{
    const auto file = folder.getChildFile ("vibe-masking-" + juce::Uuid().toString() + ".wav");
    const juce::ScopeGuard deleteFile{[&file] { file.deleteFile(); }};
    RenderOptions options;
    options.sampleRate = rate;
    options.useMasterPlugins = false;
    // Half a frame after the end, for the last frames.
    const tracktion::TimeRange range{tracktion::TimePosition::fromSeconds (std::max (0.0, start - contextSeconds)),
                                     tracktion::TimePosition::fromSeconds (end + secondsPerFrame())};
    const auto rendered = copy->render (range, file, options, control,
                                        [this] (tracktion::Edit& edit)
                                        {
                                            for (auto& channel : channels)
                                                if (auto* track = model::findTrack (edit, channel.id))
                                                    model::ensureFader (*track).setRenderTap (channel.tap.get());
                                        });
    if (!rendered.ok)
    {
        failure.emplace();
        failure->error = rendered.pendingStretch ? AnalysisRenderError::stretching : AnalysisRenderError::renderFailed;
        failure->message = rendered.error;
        failure->pendingStretch = rendered.pendingStretch;
        return {};
    }
    for (auto& channel : channels)
        channel.levels = channel.tap->finish();

    const auto find = [this] (const std::string& id)
    { return std::find_if (channels.begin(), channels.end(), [&id] (const Channel& c) { return c.id == id; }); };

    // What each group does to the tracks in it, applied from the outside in: a group stands in front of its contents,
    // and its own levels already contain what the groups around it do when its contents are reached.
    for (auto& group : channels)
    {
        if (!group.isGroup)
            continue;
        control.throwIfCancelled();
        std::vector<Channel*> contents;
        for (auto& channel : channels)
            if (channel.groupId == group.id)
                contents.push_back (&channel);
        for (std::size_t i = 0; i < group.levels.size(); ++i)
        {
            double sum = 0.0;
            for (const auto* channel : contents)
                if (channel->levels[i] > -150.0f)
                    sum += powerOf (channel->levels[i]);
            if (!(sum > 0.0))
                continue;
            const auto gain =
                std::min (largestGroupGainDb, group.levels[i] - static_cast<float> (10.0 * std::log10 (sum)));
            for (auto* channel : contents)
                channel->levels[i] = std::max (static_cast<float> (LiveSpectrum::floorDb), channel->levels[i] + gain);
        }
    }

    std::vector<MaskingTrack> tracks;
    for (const auto& id : requested)
    {
        MaskingTrack track;
        if (const auto channel = find (id); channel != channels.end())
            track.levels = channel->levels;
        track.addProminence (secondsPerFrame());
        tracks.push_back (std::move (track));
    }
    return tracks;
}
} // namespace vibe::analysis
