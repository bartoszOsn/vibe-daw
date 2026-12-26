#pragma once

#include "vibe/commands/CommandDispatcher.h"
#include "vibe/samples/SampleReading.h"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

namespace vibe::commands
{
/** `file` as an absolute path (samples.*). Only the syntax is checked: a look at the disk could block on a network
    drive. Throws invalid_params for `param`. */
[[nodiscard]] juce::File requireAbsolutePath (const std::string& path, const std::string& param);

/** T-149: what the caller of the current command wants to read. Any file with full access. With read access only files
    in the user's sample folders: permission_denied here if the path is not even written like one; the links in it are
    followed when it is opened (samples::openAudioFile). */
[[nodiscard]] samples::FileRequest requireReadableFile (CommandContext& context, const std::string& path);

/** The error of a command for a file that could not be read. */
[[noreturn]] void failToRead (const samples::ReadFailure& failure, const juce::File& file);

/** Command handlers: runs `work` (files only) on a thread of its own and serves others until it is done. nullopt if it
    takes longer than `limit`, or if the engine shuts down: then `cancel` is set and the thread is left behind, as it
   may hang on a dead network drive. So `work` must own all it uses. */
template <typename Result>
std::optional<Result> readWithLimit (CommandContext& context, std::chrono::milliseconds limit,
                                     std::function<Result (const std::atomic<bool>& cancel)> work)
{
    struct Shared
    {
        std::atomic<bool> cancel{false};
        std::mutex mutex;
        std::condition_variable changed;
        std::optional<Result> result;
        std::exception_ptr error;
    };
    const auto shared = std::make_shared<Shared>();
    std::thread (
        [shared, work = std::move (work)]
        {
            std::optional<Result> result;
            std::exception_ptr error;
            try
            {
                result = work (shared->cancel);
            }
            catch (...)
            {
                error = std::current_exception();
            }
            {
                const std::lock_guard lock (shared->mutex);
                shared->result = std::move (result);
                shared->error = error;
            }
            shared->changed.notify_all();
        })
        .detach();

    const auto deadline = std::chrono::steady_clock::now() + limit;
    for (;;)
    {
        {
            std::unique_lock lock (shared->mutex);
            if (shared->changed.wait_for (lock, std::chrono::milliseconds (2),
                                          [&] { return shared->result || shared->error; }))
            {
                if (shared->error)
                    std::rethrow_exception (shared->error);
                return std::move (shared->result);
            }
        }
        if (!context.letOthersRun() || std::chrono::steady_clock::now() >= deadline)
        {
            shared->cancel = true;
            return std::nullopt;
        }
    }
}
} // namespace vibe::commands
