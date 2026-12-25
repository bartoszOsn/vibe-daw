#pragma once

#include <juce_core/juce_core.h>

#include <algorithm>
#include <iterator>
#include <mutex>
#include <vector>

namespace vibe::test
{
/** Collects the log lines written while it exists (Tracktion's TRACKTION_LOG) and passes them on to the logger
    that was installed before (the test run's, which fails on JUCE assertions). */
class ScopedLogCapture final : public juce::Logger
{
public:
    ScopedLogCapture()
        : previous (juce::Logger::getCurrentLogger())
    {
        juce::Logger::setCurrentLogger (this);
    }
    ~ScopedLogCapture() override { juce::Logger::setCurrentLogger (previous); }
    ScopedLogCapture (const ScopedLogCapture&) = delete;
    ScopedLogCapture& operator= (const ScopedLogCapture&) = delete;

    /** How often exactly this line was written. */
    [[nodiscard]] int count (const juce::String& line) const
    {
        const std::scoped_lock lock (mutex);
        return static_cast<int> (std::count (lines.begin(), lines.end(), line));
    }

    [[nodiscard]] std::vector<juce::String> linesWith (const juce::String& text) const
    {
        const std::scoped_lock lock (mutex);
        std::vector<juce::String> found;
        std::copy_if (lines.begin(), lines.end(), std::back_inserter (found),
                      [&] (const auto& line) { return line.contains (text); });
        return found;
    }

private:
    void logMessage (const juce::String& message) override
    {
        {
            const std::scoped_lock lock (mutex);
            lines.push_back (message);
        }
        // Logger::writeToLog writes to the current logger (this): hand the line to the previous one around it.
        juce::Logger::setCurrentLogger (previous);
        juce::Logger::writeToLog (message);
        juce::Logger::setCurrentLogger (this);
    }

    juce::Logger* previous = nullptr;
    mutable std::mutex mutex;
    std::vector<juce::String> lines;
};
} // namespace vibe::test
