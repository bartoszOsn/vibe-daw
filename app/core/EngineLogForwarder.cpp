#include "vibe/app/EngineLogForwarder.h"

#include <algorithm>
#include <utility>

namespace vibe::app
{
std::optional<EngineLogEntry> classifyEngineLogLine (const juce::String& line)
{
    using Level = EngineLogEntry::Level;
    const auto text = line.trim();
    const auto after = [&text] (const char* prefix)
    { return text.substring (juce::String (prefix).length()).trimStart(); };

    if (text.startsWith ("*** ERROR:"))
        return EngineLogEntry{Level::error, after ("*** ERROR:")};
    if (text.startsWith ("Vibe DAW: warning:"))
        return EngineLogEntry{Level::warning, after ("Vibe DAW: warning:")};
    if (text.startsWith ("Vibe DAW:"))
        return EngineLogEntry{Level::error, after ("Vibe DAW:")};
    if (text.startsWith ("JUCE Assertion failure"))
        return EngineLogEntry{Level::error, text};
    if (text.startsWith ("**"))
        return EngineLogEntry{Level::warning, text.trimCharactersAtStart ("* ")};
    return std::nullopt;
}

EngineLogForwarder::EngineLogForwarder (Sink sinkToUse)
    : sink (std::move (sinkToUse))
{
}

EngineLogForwarder::~EngineLogForwarder()
{
    stopTimer();
    if (installed && juce::Logger::getCurrentLogger() == this)
        juce::Logger::setCurrentLogger (previous);
}

void EngineLogForwarder::install()
{
    if (installed)
        return;
    previous = juce::Logger::getCurrentLogger();
    installed = true;
    juce::Logger::setCurrentLogger (this);
}

void EngineLogForwarder::logMessage (const juce::String& message)
{
    juce::Logger::outputDebugString (message); // stderr or the debugger, as without a logger

    if (const auto entry = classifyEngineLogLine (message))
        add (entry->level, entry->text);
}

void EngineLogForwarder::add (EngineLogEntry::Level level, const juce::String& text)
{
    Kept message{{level, text.substring (0, maxTextLength)}, juce::Time::currentTimeMillis(), 0};

    const std::scoped_lock lock (mutex);
    if (kept.size() > sent && kept.back().entry.level == level && kept.back().entry.text == message.entry.text)
    {
        ++kept.back().repeats;
        return;
    }
    if (kept.size() >= maxKept)
    {
        // Of a flood that the page has not seen yet the beginning tells most.
        if (sent == 0)
        {
            ++dropped;
            return;
        }
        kept.pop_front();
        --sent;
    }
    kept.push_back (std::move (message));
}

void EngineLogForwarder::pageLoaded()
{
    JUCE_ASSERT_MESSAGE_THREAD;
    {
        const std::scoped_lock lock (mutex);
        sent = 0;
    }
    pageReady = true;
    flush();
    startTimer (flushIntervalMs);
}

void EngineLogForwarder::flush()
{
    JUCE_ASSERT_MESSAGE_THREAD;
    if (!pageReady)
        return;

    juce::Array<juce::var> entries;
    int left = 0;
    {
        const std::scoped_lock lock (mutex);
        const auto end = std::min (kept.size(), sent + maxPerFlush);
        for (; sent < end; ++sent)
        {
            const auto& message = kept[sent];
            juce::DynamicObject::Ptr object (new juce::DynamicObject());
            object->setProperty ("level", message.entry.level == EngineLogEntry::Level::error ? "error" : "warning");
            object->setProperty ("time", static_cast<juce::int64> (message.time));
            object->setProperty ("text", message.entry.text);
            object->setProperty ("repeats", message.repeats);
            entries.add (juce::var (object.get()));
        }
        // Told after the messages that came before them.
        if (sent == kept.size())
            left = std::exchange (dropped, 0);
    }
    if (entries.isEmpty() && left == 0)
        return;

    juce::DynamicObject::Ptr payload (new juce::DynamicObject());
    payload->setProperty ("entries", entries);
    payload->setProperty ("dropped", left);
    if (sink)
        sink (juce::var (payload.get()));
}
} // namespace vibe::app
