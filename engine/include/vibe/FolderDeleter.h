#pragma once

#include <juce_core/juce_core.h>

#include <condition_variable>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

namespace vibe
{
/**
    Deletes folders on a background thread (T-215). A busy disk can hold a call for seconds, too long for the message
    thread. The destructor waits until everything is deleted. Message thread only; see deleteFolderInBackground()
    (EngineHost.h).
*/
class FolderDeleter final
{
public:
    FolderDeleter() = default;
    ~FolderDeleter();
    FolderDeleter (const FolderDeleter&) = delete;
    FolderDeleter& operator= (const FolderDeleter&) = delete;

    void deleteFolder (const juce::File& folder);

    /** Tests only: called on the thread before each folder is deleted. */
    void setHookForTests (std::function<void()> hook);

private:
    void run();

    std::mutex mutex;
    std::condition_variable changed;
    std::vector<juce::File> waiting;
    std::function<void()> beforeDeletion;
    bool stopping = false;
    std::thread thread; ///< started by the first deleteFolder()
};
} // namespace vibe
