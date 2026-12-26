#pragma once

#include "vibe/analysis/AnalysisRender.h"
#include "vibe/analysis/Masking.h"

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace vibe::analysis
{
/**
    T-150: the levels of many tracks over a time range, for findMasking(), from one render. The tracks play together, as
    in the mix, and a tap behind every fader measures while it renders. So 16 tracks take about as long as one render of
    the song, their audio is never held in memory, and group effects get the signal they get in the mix.

    A track is measured behind its own fader; what the groups around it do is added per frequency and moment: the level
    behind the group's fader against the sum of the levels of its tracks.

    In two parts like AnalysisRender. Create and destroy on the message thread.
*/
class MaskingRender final
{
public:
    /** `trackIds`: tracks and groups, none of them muted or a return track. Seconds of song time. */
    MaskingRender (model::Project& project, const std::vector<std::string>& trackIds, double startSeconds,
                   double endSeconds, double sampleRate, const juce::File& scratchFolder,
                   const std::function<void()>& betweenSteps);
    ~MaskingRender();
    MaskingRender (const MaskingRender&) = delete;
    MaskingRender& operator= (const MaskingRender&) = delete;

    /** Why it cannot render. */
    [[nodiscard]] const std::optional<AnalysisRenderResult>& problem() const noexcept { return refused; }

    /** On the task's thread, once: a MaskingTrack per track id, with prominence. Frame n is centred n *
        secondsPerFrame() after the start. `failure` is set instead if the render failed. Throws TaskCancelled. */
    [[nodiscard]] std::vector<MaskingTrack> run (const TaskControl& control,
                                                 std::optional<AnalysisRenderResult>& failure);

    [[nodiscard]] double secondsPerFrame() const noexcept;

private:
    class Tap;
    struct Channel;

    const double start;
    const double end;
    const double rate;
    const juce::File folder;
    std::vector<std::string> requested;
    std::vector<Channel> channels; ///< the requested ones and all that plays in the groups around them
    std::optional<AnalysisRenderResult> refused;
    std::unique_ptr<RenderCopy> copy; ///< destroyed before the taps
};
} // namespace vibe::analysis
