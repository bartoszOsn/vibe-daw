#pragma once

#include <juce_core/juce_core.h>

#include <cstdint>
#include <deque>

namespace vibe::analysis
{
/**
    Engine-owned folder for analysis output files that clients read by path (spectrogram PNGs of analysis.analyze,
    T-063). Writing here does not count as writing files under the ADR-021 `mutates` rule.

    - Location: a private folder "vibe-analysis-<uuid>" in `parent` (by default the system temp folder), created on
      the first write.
    - Retention: only the newest maxKeptFiles files written through this object are kept; older ones are deleted
      when a new one is written, so a long agent session does not fill the disk.
    - The destructor deletes the folder with everything in it (engine exit). A crashed engine leaves it behind in the
      temp folder, where the operating system's temp cleanup removes it.

    Message thread only (like the command layer that owns it).
*/
class AnalysisOutputs final
{
public:
    /** Files kept at most; older ones are deleted on the next write. */
    static constexpr int maxKeptFiles = 16;

    explicit AnalysisOutputs (const juce::File& parent = juce::File::getSpecialLocation (juce::File::tempDirectory));
    ~AnalysisOutputs();

    AnalysisOutputs (const AnalysisOutputs&) = delete;
    AnalysisOutputs& operator= (const AnalysisOutputs&) = delete;

    /** The folder (it may not exist yet). */
    [[nodiscard]] const juce::File& folder() const noexcept { return path; }

    /** Creates the folder if it does not exist; false if that fails. */
    bool ensureFolder();

    /** Writes `data` into a new file "<stem>-<n>.<extension>" (n counts up per object), then deletes the oldest
        files beyond maxKeptFiles. Returns the new file, or an invalid juce::File (and keeps nothing) if writing
        failed. */
    [[nodiscard]] juce::File write (const juce::MemoryBlock& data, const juce::String& stem,
                                    const juce::String& extension);

private:
    juce::File path;
    std::deque<juce::File> written;
    std::uint64_t counter = 0;
};
} // namespace vibe::analysis
