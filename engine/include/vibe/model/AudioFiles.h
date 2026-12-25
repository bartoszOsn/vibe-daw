#pragma once

#include "vibe/model/Clips.h"
#include "vibe/model/Project.h"

#include <tracktion_engine/tracktion_engine.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <variant>

namespace vibe::model
{
/**
    Audio files of a project (T-021).

    Store: every imported file is copied into `<audioRoot>/audio/` (Project::audioRoot(): the project folder, or a
    private staging folder before the first save) under the name `<sha256>.<ext>`, where <sha256> is the SHA-256 of
    the file's bytes (64 lowercase hex digits) and <ext> is `wav`, `aiff` or `flac` according to the format JUCE
    detected from the content (not the source's extension). Identical files are therefore stored once, and a stored
    file never changes. Audio clips reference their file with the relative source path `audio/<sha256>.<ext>`
    (Tracktion's IDs::source), which Tracktion resolves next to the Edit file (Project::setFolder()), so a project
    folder is self-contained and can be moved.

    Stored files are never deleted (undo of an import, deleting a clip): unused files are a later cleanup.
    Message thread only.
*/

/** Formats clip.importAudio accepts. */
enum class AudioFileFormat
{
    wav,
    aiff,
    flac,
};

/** File name extension (without dot) used in the store for `format`. */
[[nodiscard]] const char* storeExtension (AudioFileFormat format) noexcept;

/** What a readable audio file contains. */
struct AudioFileInfo
{
    AudioFileFormat format = AudioFileFormat::wav;
    double sampleRate = 0.0;
    std::int64_t lengthInSamples = 0;
    int numChannels = 0;

    [[nodiscard]] double lengthInSeconds() const noexcept { return static_cast<double> (lengthInSamples) / sampleRate; }
};

/** Why an audio file could not be imported. */
enum class AudioFileError
{
    notFound,    ///< the file does not exist
    unsupported, ///< not a readable WAV/AIFF/FLAC file with at least one sample (or a directory)
    ioError,     ///< reading or writing the file system failed
};

struct AudioFileFailure
{
    AudioFileError error = AudioFileError::ioError;
    std::string message;
    std::string path; ///< file system path the failure is about
};

/** Reads the header of `file` with JUCE's WAV, AIFF and FLAC readers (format detected from the content). */
[[nodiscard]] std::variant<AudioFileInfo, AudioFileFailure> probeAudioFile (const juce::File& file);

/** Opens `file` with JUCE's WAV, AIFF or FLAC reader (format detected from the content), or nullptr. */
[[nodiscard]] std::unique_ptr<juce::AudioFormatReader> createAudioFileReader (const juce::File& file);

/** A file in the store. */
struct StoredAudioFile
{
    std::string relativePath; ///< `audio/<sha256>.<ext>`, the clip's source path
    juce::File file;          ///< absolute location
    AudioFileInfo info;       ///< of the stored copy
};

/** Runs the work given to it and returns when it is done. */
using WorkRunner = std::function<void (const std::function<void()>& work)>;

/** Copies `source` into the project's store (see above) unless an identical file is already there. The copy is
    written to a temporary file in the store, hashed and probed, then renamed to its final name, so the stored
    bytes are exactly the ones that were hashed and a failure leaves no file behind. `runFileWork` (T-207) may do the
    copying and hashing on another thread; without it that happens here. */
[[nodiscard]] std::variant<StoredAudioFile, AudioFileFailure>
storeAudioFile (Project& project, const juce::File& source, const WorkRunner& runFileWork = {});

/** T-073: moves a file recorded into `<audioRoot>/audio/` (Recording.h) into the project's store under its store name,
    without copying when it can (a rename within the store folder). A file recorded in another folder (the project was
    saved for the first time meanwhile, so the store moved) or one the system refuses to rename is copied atomically
    and then deleted (if the deletion fails the leftover is not a store file and is never referenced). If the store
    already has the same content, the recorded file is just deleted. `runFileWork` as for
    storeAudioFile() (T-213). */
[[nodiscard]] std::variant<StoredAudioFile, AudioFileFailure>
storeRecordedAudioFile (Project& project, const juce::File& recorded, const WorkRunner& runFileWork = {});

/** True if `name` has the form of a store file name (`<64 lowercase hex>.<wav|aiff|flac>`). */
[[nodiscard]] bool isStoreFileName (const juce::String& name);

/** Changes when the content of `file` does: for a file in the store its name, for others path, size and time. For
   caches of what was computed from a file. */
[[nodiscard]] std::string audioFileIdentity (const juce::File& file);

/** Copies every store file of `fromRoot/audio` that `toRoot/audio` does not have yet into `toRoot/audio` (each one
    atomically). Used by saveProject for "save as" and for the first save of a staged project. Copies all store
    files, not only those of clips currently in the Edit, so clips restored by undo after the save still find their
    audio. Returns the failure of the first file that could not be copied. */
[[nodiscard]] std::optional<AudioFileFailure> copyAudioStore (const juce::File& fromRoot, const juce::File& toRoot);

/** The audio clip on an arrangement track with this id, or nullptr. */
[[nodiscard]] tracktion::WaveAudioClip* findAudioClip (tracktion::Edit& edit, std::string_view clipId);

/** Inserts an audio clip playing all of `stored` from `startBeats` on `track` (its length in beats follows from the
    file length at the tempo at that position). Returns nullptr if Tracktion refused. */
tracktion::WaveAudioClip::Ptr insertAudioClip (tracktion::AudioTrack& track, const juce::String& name,
                                               const StoredAudioFile& stored, double startBeats);

/** T-073: inserts an audio clip playing `stored` from its start over `range` (a recorded take) on `track`, replacing
    what the track has in that range (Tracktion's deleteRegion: clips are shortened, split or removed). Returns nullptr
    if Tracktion refused. */
tracktion::WaveAudioClip::Ptr insertRecordedAudioClip (tracktion::AudioTrack& track, const juce::String& name,
                                                       const StoredAudioFile& stored, tracktion::TimeRange range);

/** Song range in beats that an audio clip of `lengthSeconds` starting at `startBeats` would cover. */
[[nodiscard]] BeatSpan audioClipSpan (tracktion::Edit& edit, double startBeats, double lengthSeconds);

/** The clip as reported by project.get (kind audio, start/length rounded, color, muted, audioFile, gainDb,
    fadeIn/fadeOut/offset in beats rounded with roundBeats()). */
[[nodiscard]] schema::Clip toSchemaClip (tracktion::WaveAudioClip& clip);
} // namespace vibe::model
