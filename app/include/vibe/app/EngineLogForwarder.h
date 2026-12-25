#pragma once

#include <juce_events/juce_events.h>

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <optional>

namespace vibe::app
{
/** A warning or an error of the engine, as the page's console shows it. */
struct EngineLogEntry
{
    enum class Level
    {
        warning,
        error,
    };
    Level level = Level::error;
    juce::String text;
};

/** The warning or error in a line written to juce::Logger, or nothing for plain information (Tracktion logs its devices
    and settings, too). Errors: Tracktion's "*** ERROR: ...", JUCE's failed assertions (debug builds) and the engine's
    own "Vibe DAW: ...". Warnings: "Vibe DAW: warning: ..." and Tracktion's other "** ..." lines. */
[[nodiscard]] std::optional<EngineLogEntry> classifyEngineLogLine (const juce::String& line);

/** Passes the engine's warnings and errors on to the page, whose console shows them next to the UI's own (T-221, only
   in the staging app). It is a juce::Logger, so it gets what JUCE, Tracktion and the engine log on any thread; the
   audio thread never logs.

    The newest messages are kept. Those from before the page loaded reach it as soon as it has, and again after a
    reload, which empties the console. A flood costs little: at most maxPerFlush messages go to the page per flush, the
    same message again only counts up, and what does not fit into the queue is counted and left out. */
class EngineLogForwarder final : public juce::Logger, private juce::Timer
{
public:
    static constexpr std::size_t maxKept = 300;
    static constexpr std::size_t maxPerFlush = 50;
    static constexpr int flushIntervalMs = 200;
    static constexpr int maxTextLength = 2000;

    /** Gets { entries: [{ level: "warning"|"error", time: ms since 1970, text, repeats }], dropped } on the message
        thread. `repeats`: how often the message came again; `dropped`: messages left out since the last payload. */
    using Sink = std::function<void (const juce::var& payload)>;

    explicit EngineLogForwarder (Sink sinkToUse);
    ~EngineLogForwarder() override;

    /** Makes this the current juce::Logger until it is destroyed. */
    void install();

    /** Any thread but the audio thread. */
    void add (EngineLogEntry::Level level, const juce::String& text);

    /** The page (again) listens: sends what is kept, and from now on what comes. Message thread. */
    void pageLoaded();

    /** Sends what is waiting, at most maxPerFlush messages. Called by a timer. Message thread. */
    void flush();

    void logMessage (const juce::String& message) override;

private:
    struct Kept
    {
        EngineLogEntry entry;
        std::int64_t time = 0;
        int repeats = 0;
    };

    void timerCallback() override { flush(); }

    Sink sink;
    juce::Logger* previous = nullptr;
    bool installed = false;
    bool pageReady = false; // message thread

    std::mutex mutex;
    std::deque<Kept> kept;
    std::size_t sent = 0; // the first `sent` of `kept` have reached the page
    int dropped = 0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (EngineLogForwarder)
};
} // namespace vibe::app
