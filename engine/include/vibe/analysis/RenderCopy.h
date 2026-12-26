#pragma once

#include "vibe/BackgroundTask.h"
#include "vibe/analysis/OfflineRender.h"
#include "vibe/model/ClipWarp.h"

#include <tracktion_engine/tracktion_engine.h>

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace vibe::model
{
class Project;
}

namespace vibe::analysis
{
/**
    T-213: the project as it is at one moment, for a render that runs while the project plays and is edited
    (docs/decisions/T-213.md).

    The constructor copies the state: a tree of values and the state of every hosted plugin, no plugins. render() then
    builds a temporary Edit from it, in steps on the message thread (one track or hosted plugin each), renders it on the
    task's thread and takes it apart again. Nothing of this touches the project, which may change, be replaced or be
    closed meanwhile: the audio files it uses stay (also the private folder of an unsaved project).

    Create and destroy on the message thread.
*/
class RenderCopy final
{
public:
    /** Runs a step on the message thread. */
    using StepRunner = std::function<void (const std::function<void()>&)>;

    /** `trackIds`: only these tracks and groups (AnalysisTarget; unknown ids are ignored), else everything.
        `betweenSteps` is called between reading the states of two hosted plugins; the project must not change in it. */
    explicit RenderCopy (model::Project& project,
                         const std::optional<std::vector<std::string>>& trackIds = std::nullopt,
                         const std::function<void()>& betweenSteps = {});
    ~RenderCopy();
    RenderCopy (const RenderCopy&) = delete;
    RenderCopy& operator= (const RenderCopy&) = delete;

    /** The stretched audio of the warped clips in the copy, kept while the copy lives. The constructor waited for it as
        WarpedAudioHold does; if it has an error, do not render. */
    [[nodiscard]] const model::WarpedAudioHold& warpedAudio() const noexcept { return stretched; }

    /** Once, on the task's thread. OfflineRender::run() of the copy. `prepare` gets the temporary Edit on the message
        thread before it is rendered (T-150). */
    [[nodiscard]] RenderResult render (tracktion::TimeRange range, const juce::File& destination,
                                       const RenderOptions& options, const TaskControl& control,
                                       const std::function<void (tracktion::Edit&)>& prepare = {});

    /** The temporary Edit, built with `runStep`; the caller owns it. nullptr if Tracktion cannot create it. Once. */
    [[nodiscard]] std::unique_ptr<tracktion::Edit> build (const StepRunner& runStep);

private:
    tracktion::Engine& engine;
    juce::ValueTree state;
    model::WarpedAudioHold stretched;
    std::shared_ptr<const void> audioFiles; ///< Project::keepAudioFiles()
    std::function<juce::File()> editFile;
    std::unique_ptr<tracktion::Edit> edit;
    OfflineRender offlineRender; ///< destroyed before the Edit
};
} // namespace vibe::analysis
