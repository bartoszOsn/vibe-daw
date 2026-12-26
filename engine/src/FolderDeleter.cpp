#include "vibe/FolderDeleter.h"

#include <system_error>
#include <utility>

namespace vibe
{
FolderDeleter::~FolderDeleter()
{
    {
        const std::scoped_lock lock (mutex);
        stopping = true;
    }
    changed.notify_all();
    if (thread.joinable())
        thread.join();
}

void FolderDeleter::deleteFolder (const juce::File& folder)
{
    if (!thread.joinable())
    {
        try
        {
            thread = std::thread ([this] { run(); });
        }
        catch (const std::system_error&) // no thread: delete it here
        {
            folder.deleteRecursively();
            return;
        }
    }
    {
        const std::scoped_lock lock (mutex);
        waiting.push_back (folder);
    }
    changed.notify_all();
}

void FolderDeleter::setHookForTests (std::function<void()> hook)
{
    const std::scoped_lock lock (mutex);
    beforeDeletion = std::move (hook);
}

void FolderDeleter::run()
{
    std::unique_lock lock (mutex);
    for (;;)
    {
        changed.wait (lock, [this] { return !waiting.empty() || stopping; });
        if (waiting.empty())
            return;
        const auto folders = std::exchange (waiting, {});
        const auto hook = beforeDeletion;
        lock.unlock();
        for (const auto& folder : folders)
        {
            if (hook)
                hook();
            folder.deleteRecursively();
        }
        lock.lock();
    }
}
} // namespace vibe
