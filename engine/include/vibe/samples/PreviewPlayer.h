#pragma once

#include "vibe/audio/PreviewMixer.h"
#include "vibe/samples/SampleReading.h"

#include <tracktion_engine/tracktion_engine.h>

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace vibe::samples
{
/**
    T-149: plays one audio file at a time at the output, beside whatever the project does (audio::PreviewMixer).

    Threading: call everything on the message thread; nothing here waits for the disk except start(), which lets the
    caller serve others meanwhile. Every preview has a thread of its own that opens and reads the file. It shares
   nothing with the engine but the mixer, so one that hangs on a dead network drive is left behind, on quit too.
*/
class PreviewPlayer final
{
public:
    /** Who started a preview (the client id of the RPC server, 0 for others). */
    using Owner = std::uint64_t;
    using Opener = std::function<std::variant<std::unique_ptr<juce::AudioFormatReader>, ReadFailure>()>;

    enum class EndReason
    {
        finished,
        stopped,       ///< by a command, or its client disconnected
        replaced,      ///< by another preview
        deviceChanged, ///< the audio device was changed or closed
        failed         ///< the file could not be read to its end
    };

    struct Ended
    {
        std::int64_t id = 0;
        EndReason reason = EndReason::finished;
    };

    struct Status
    {
        std::int64_t id = 0;
        juce::File file;
        double positionSeconds = 0.0;
        double lengthSeconds = 0.0;
        double volumeDb = 0.0;
    };

    enum class StartProblem
    {
        noDevice,
        tooSlow, ///< the file did not open within openTimeout
        tooMany, ///< too many files that do not open yet
        stopped, ///< by stop() or stopOf(), while the file was being opened
        givenUp  ///< the engine is shutting down
    };

    explicit PreviewPlayer (tracktion::Engine& engineToUse);
    /** Fades out, then waits up to `shutdownTimeout` for the threads. */
    ~PreviewPlayer();
    PreviewPlayer (const PreviewPlayer&) = delete;
    PreviewPlayer& operator= (const PreviewPlayer&) = delete;

    /** Opens the file (`open` runs on the preview's thread) and plays it. The preview before it fades out once the file
        is open, so a failed start leaves that alone. `whileWaiting` is called again and again until then; false gives
        up. */
    [[nodiscard]] std::variant<Status, StartProblem, ReadFailure> start (const juce::File& file, Owner owner,
                                                                         double volumeDb, Opener open,
                                                                         const std::function<bool()>& whileWaiting);

    /** Fades out the preview that plays, or only if it is `id`, and gives up one whose file is still being opened.
        False if there is none. */
    bool stop (std::optional<std::int64_t> id = std::nullopt);
    /** The same for what `owner` started, also if it is still being opened. */
    void stopOf (Owner owner);
    /** Changes the volume of the preview that plays; false if there is none. */
    bool setVolume (double volumeDb);

    /** The preview that plays (or is about to), if any. */
    [[nodiscard]] std::optional<Status> current();
    /** The previews that ended since the last call, each once. */
    [[nodiscard]] std::vector<Ended> takeEnded();

    /** Longest wait of start(); tests shorten it. */
    std::chrono::milliseconds openTimeout{3000};
    std::chrono::milliseconds shutdownTimeout{2000};

private:
    struct Preview;

    /** The thread of a preview. Must not use the player. */
    static void run (const std::shared_ptr<Preview>& preview, const std::shared_ptr<audio::PreviewMixer>& mixer,
                     const Opener& open) noexcept;
    static void play (Preview& preview, audio::PreviewMixer& mixer, const Opener& open);
    void stop (Preview& preview, EndReason reason);
    /** Forgets previews whose thread has ended and notes how those that were announced ended. */
    void update();
    [[nodiscard]] Status statusOf (const Preview& preview) const;

    tracktion::Engine& engine;
    const std::shared_ptr<audio::PreviewMixer> mixer = std::make_shared<audio::PreviewMixer>();
    bool attached = false;                          ///< the mixer is a callback of the device manager
    std::vector<std::shared_ptr<Preview>> previews; ///< the newest last
    std::vector<Ended> endedPreviews;
    std::int64_t lastId = 0;
};
} // namespace vibe::samples
