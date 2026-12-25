#pragma once

#include "vibe/BackgroundTask.h"
#include "vibe/model/ClipWarp.h"

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_core/juce_core.h>
#include <tracktion_engine/tracktion_engine.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace vibe::model
{
class Project;
}

namespace vibe
{
class OfflineRender;
}

namespace vibe::analysis
{
class RenderCopy;

/**
    What an analysis render ("ears", T-059) renders.

    - tracks: the given tracks and groups (one or more ids from project.get), summed. Each track contributes its
      clips, its devices and its fader (volume and pan, ADR-057); its sends, the return tracks, the other tracks and
      the master chain (master devices, master volume and pan) are left out. Mute and solo states in the project
      are ignored, including the rendered tracks' own mute: the result is what the tracks themselves sound like,
      whatever is soloed or muted for listening. A return track can be listed; without its senders it has no
      input, so it renders silence. A group (T-123) contributes its processed sum: its tracks through its devices and
      fader, without the groups around it. A muted track in it stays silent, as it is not in the sum; its solo states
      are ignored. A track listed together with its group is in the group's sum already and not added again. A track
      listed without its group is rendered as it goes into the group.
    - master: the full mix as playback would produce it: every track with its sends, the returns, the master
      chain, and the project's mute and solo states (a soloed track silences the others, as in playback).
*/
struct AnalysisTarget
{
    enum class Kind
    {
        tracks,
        master
    };

    Kind kind = Kind::master;
    std::vector<std::string> trackIds; ///< Kind::tracks only; duplicates are ignored.

    [[nodiscard]] static AnalysisTarget master() { return {}; }
    [[nodiscard]] static AnalysisTarget tracks (std::vector<std::string> ids)
    {
        return {Kind::tracks, std::move (ids)};
    }
};

/** Limits of renderForAnalysis() arguments (outside them it returns invalidArgument / invalidRange). */
inline constexpr double minAnalysisSampleRate = 8000.0;
inline constexpr double maxAnalysisSampleRate = 384000.0;
inline constexpr int minAnalysisBlockSize = 16;
inline constexpr int maxAnalysisBlockSize = 8192;
/** Defensive upper bound on the range length (seconds of song time). The whole render is held in memory (about
    0.7 GB for 30 minutes at 48 kHz), so callers facing clients (analysis.analyze, T-063) must cap the range to a
    much smaller length themselves; this bound only protects the engine from absurd requests. */
inline constexpr double maxAnalysisRangeSeconds = 30.0 * 60.0;

/** Settings of an analysis render. */
struct AnalysisRenderOptions
{
    /** Sample rate in Hz (minAnalysisSampleRate..maxAnalysisSampleRate). */
    double sampleRate = 48000.0;

    /** Processing block size in samples (minAnalysisBlockSize..maxAnalysisBlockSize; does not change the
        result). */
    int blockSize = 512;

    /** If set, the render is also kept as a 32-bit float stereo WAV at this path (replaced if it exists). If not
        set, a uniquely named temporary WAV is written into scratchFolder and deleted before returning. */
    juce::File keepWavAt;

    /** Folder for the temporary WAV when keepWavAt is not set; default: the system temp folder. */
    juce::File scratchFolder;
};

/** Why an analysis render failed. */
enum class AnalysisRenderError
{
    none,
    invalidTarget,   ///< Empty track list, an unknown track id, or "master" given as a track id.
    invalidRange,    ///< Not finite, negative start, end <= start, shorter than one sample or longer than
                     ///< maxAnalysisRangeSeconds.
    invalidArgument, ///< Unsupported render settings (sample rate or block size out of range).
    stretching,      ///< T-132: warped clips are still being stretched (pendingStretch).
    renderFailed     ///< The offline render itself failed (I/O, Tracktion).
};

/** Outcome of renderForAnalysis(). No exceptions: check ok() / error. */
struct AnalysisRenderResult
{
    AnalysisRenderError error = AnalysisRenderError::none;
    std::string message;                                 ///< Human-readable reason when the render failed.
    std::optional<model::PendingStretch> pendingStretch; ///< Set with error == stretching.
    juce::AudioBuffer<float> audio; ///< Stereo, exactly round(range seconds * sampleRate) samples per channel.
    double sampleRate = 0.0;
    juce::File wavFile; ///< options.keepWavAt when it was set, else invalid (the temporary file is gone).

    [[nodiscard]] bool ok() const noexcept { return error == AnalysisRenderError::none; }
};

/** T-123: the temporary copy of the project's Edit that a `tracks` render uses, reduced to the tracks and groups with
    these ids (unknown ids are ignored). T-136: tracks that the sidechains of these need stay in the copy too, but are
    not heard (vibe/audio/Sidechain.h, isRenderedTrack), so a ducked track sounds as in the mix. For export.audio;
    render it without the master chain. Returns nullptr if Tracktion cannot create it. */
[[nodiscard]] std::unique_ptr<tracktion::Edit> createTracksEdit (model::Project& project,
                                                                 const std::vector<std::string>& trackIds);

/**
    Renders the beat range [startBeat, endBeat) of `target` offline into memory (T-059; consumed by analysis.analyze,
    T-063). Internal engine API, not a command.

    The render runs on a temporary copy of the project's Edit (built from a copy of its state reduced to the target,
    with the current state chunk of every hosted plugin that remains in the copy written into it), so the project
    itself, its undo history, its dirty flag and a running live playback are not touched; hosted plugins left out of
    a track render (tracks it does not need, the master chain) are not even asked for their state. Each call
    instantiates the copied plugins again (VST3 instances too).

    Time: the render starts cold at startBeat like playback started there (nothing from before the range, e.g. a
    reverb or release tail of earlier notes, is heard; notes already held at startBeat are started by Tracktion as
    on a playback start) and stops hard at endBeat (notes held past it are cut, no release tail is added). Callers
    who need tails or context widen the range themselves.

    The whole render is held in memory (stereo float) and written to a WAV first: callers must cap the range length
    (T-063, analysis.analyze); ranges longer than maxAnalysisRangeSeconds are refused as invalidRange.

    Message thread only. Blocks while running a nested message loop (as renderToWav); the command layer must not
    run other commands on this project meanwhile (ADR-012).
*/
[[nodiscard]] AnalysisRenderResult renderForAnalysis (model::Project& project, const AnalysisTarget& target,
                                                      double startBeat, double endBeat,
                                                      const AnalysisRenderOptions& options = {});

/**
    T-213: renderForAnalysis() in two parts, so that the project can change and play while it renders. The constructor
    checks the arguments and copies the project's state (RenderCopy; `betweenSteps` as there); run() renders the copy on
    a thread of its own. Create and destroy on the message thread.
*/
class AnalysisRender final
{
public:
    AnalysisRender (model::Project& project, const AnalysisTarget& target, double startBeat, double endBeat,
                    const AnalysisRenderOptions& options, const std::function<void()>& betweenSteps = {});
    ~AnalysisRender();
    AnalysisRender (const AnalysisRender&) = delete;
    AnalysisRender& operator= (const AnalysisRender&) = delete;

    /** Why it cannot render; run() would return the same. */
    [[nodiscard]] const std::optional<AnalysisRenderResult>& problem() const noexcept { return refused; }

    /** On the task's thread, once. Throws TaskCancelled. */
    [[nodiscard]] AnalysisRenderResult run (const TaskControl& control);

private:
    std::optional<AnalysisRenderResult> prepare (model::Project& project, const AnalysisTarget& target,
                                                 double startBeat, double endBeat,
                                                 const std::function<void()>& betweenSteps);

    AnalysisRenderOptions options;
    bool useMasterPlugins;
    tracktion::TimeRange range;
    std::unique_ptr<RenderCopy> copy;
    std::optional<AnalysisRenderResult> refused;
};

/** T-213: renders an Edit that nothing else uses (OfflineRender) into memory, as below. On the task's thread. */
[[nodiscard]] AnalysisRenderResult renderEditForAnalysis (OfflineRender& render, tracktion::Edit& edit,
                                                          tracktion::TimeRange range,
                                                          const AnalysisRenderOptions& options, bool useMasterPlugins,
                                                          const TaskControl& control);

/** Renders the time range of an Edit the caller owns (e.g. a temporary Edit, analysis.audition T-065) offline into
    memory, as renderForAnalysis() does with its copy: stereo 32-bit float, written to a WAV (options.keepWavAt or a
    deleted temporary file) and read back. `useMasterPlugins` includes the master chain. Refuses the same settings and
    range lengths as renderForAnalysis(). Stops and releases any playback context of `edit` (renderToWav). Message
    thread only; blocks while running a nested message loop. */
[[nodiscard]] AnalysisRenderResult renderEditForAnalysis (tracktion::Edit& edit, tracktion::TimeRange range,
                                                          const AnalysisRenderOptions& options, bool useMasterPlugins);

/** Context rendered before an analysed range (T-063, analysis.analyze): up to this much song time before the range
    start (less near the song start) is rendered and then left out of the statistics, so tails of earlier notes and
    effects reaching into the range are heard and the true peak at the range start sees the real signal. (Tracktion's
    renderer itself pre-rolls only about a quarter of a second before the render start, enough for synth releases
    but not for delay or reverb tails.) */
inline constexpr double analysisContextBeforeSeconds = 2.0;

/** Context rendered after an analysed range: only for the true-peak interpolation filter at the range end (ADR-061);
    much longer than the filter (24 taps per phase) at any supported sample rate. */
inline constexpr double analysisContextAfterSeconds = 0.01;

/** Where an analysed range lies inside its render with context (see analysisWindow()). */
struct AnalysisWindow
{
    double renderStartBeat = 0.0; ///< Render range for renderForAnalysis(): the range widened by the context.
    double renderEndBeat = 0.0;
    std::int64_t offset = 0; ///< First sample of the analysed range in the render.
    std::int64_t length = 0; ///< Samples of the analysed range: round(range seconds * sampleRate).
};

/** The render range (the beat range [startBeat, endBeat) widened by analysisContextBeforeSeconds, never before 0, and
    analysisContextAfterSeconds) and the position of the range in that render at `sampleRate`, using the project's
    tempo map. Expects 0 <= startBeat < endBeat (finite); offset + length never exceeds the render's length. */
[[nodiscard]] AnalysisWindow analysisWindow (model::Project& project, double startBeat, double endBeat,
                                             double sampleRate);
} // namespace vibe::analysis
