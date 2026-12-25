#include "vibe/model/AudioFiles.h"

#include "vibe/model/AudioClipEdits.h"
#include "vibe/model/ClipEdits.h"
#include "vibe/model/ClipLoops.h"
#include "vibe/model/ClipWarp.h"
#include "vibe/model/ProjectFile.h"
#include "vibe/model/TrackColours.h"
#include "vibe/model/Tracks.h"

#include <juce_cryptography/juce_cryptography.h>

#include <memory>

namespace vibe::model
{
namespace
{
AudioFileFailure audioFailure (AudioFileError error, std::string message, const juce::File& file)
{
    return AudioFileFailure{error, std::move (message), file.getFullPathName().toStdString()};
}

/** Opens `file` with JUCE's reader for the first accepted format (WAV, AIFF, FLAC) that understands its content,
    whatever its extension. Ogg/MP3/platform codecs are deliberately not tried, so the accepted set is the same on
    every platform. */
std::pair<std::unique_ptr<juce::AudioFormatReader>, AudioFileFormat> openReader (const juce::File& file)
{
    juce::WavAudioFormat wav;
    juce::AiffAudioFormat aiff;
    juce::FlacAudioFormat flac;
    const std::pair<juce::AudioFormat*, AudioFileFormat> candidates[] = {
        {&wav, AudioFileFormat::wav}, {&aiff, AudioFileFormat::aiff}, {&flac, AudioFileFormat::flac}};

    for (const auto& [format, kind] : candidates)
    {
        auto stream = std::make_unique<juce::FileInputStream> (file);
        if (!stream->openedOk())
            break;
        // On success the reader owns the stream (JUCE API); on failure it is left to us.
        if (std::unique_ptr<juce::AudioFormatReader> reader (format->createReaderFor (stream.get(), false));
            reader != nullptr)
        {
            (void)stream.release();
            return {std::move (reader), kind};
        }
    }
    return {nullptr, AudioFileFormat::wav};
}

std::optional<juce::String> sha256Hex (const juce::File& file)
{
    juce::FileInputStream stream (file);
    if (!stream.openedOk())
        return std::nullopt;
    const juce::SHA256 hash (stream);
    if (stream.getPosition() != file.getSize())
        return std::nullopt; // read error
    return hash.toHexString();
}

/** Copies `source` to `target` via a temporary sibling file, so `target` never exists half-written. */
bool copyAtomically (const juce::File& source, const juce::File& target)
{
    juce::TemporaryFile temp (target, juce::TemporaryFile::useHiddenFile);
    return source.copyFileTo (temp.getFile()) && temp.overwriteTargetFileWithTemporary();
}
} // namespace

const char* storeExtension (AudioFileFormat format) noexcept
{
    switch (format)
    {
    case AudioFileFormat::aiff:
        return "aiff";
    case AudioFileFormat::flac:
        return "flac";
    case AudioFileFormat::wav:
        break;
    }
    return "wav";
}

std::variant<AudioFileInfo, AudioFileFailure> probeAudioFile (const juce::File& file)
{
    if (file.isDirectory())
        return audioFailure (AudioFileError::unsupported, "Not an audio file but a folder", file);
    if (!file.existsAsFile())
        return audioFailure (AudioFileError::notFound, "Audio file does not exist", file);

    if (const juce::FileInputStream stream (file); !stream.openedOk())
        return audioFailure (AudioFileError::ioError,
                             "Cannot read the audio file: " + stream.getStatus().getErrorMessage().toStdString(), file);

    const auto [reader, format] = openReader (file);
    if (reader == nullptr)
        return audioFailure (AudioFileError::unsupported, "Not a readable WAV, AIFF or FLAC file", file);

    AudioFileInfo info;
    info.format = format;
    info.sampleRate = reader->sampleRate;
    info.lengthInSamples = reader->lengthInSamples;
    info.numChannels = static_cast<int> (reader->numChannels);

    if (!(info.sampleRate > 0.0) || info.numChannels <= 0)
        return audioFailure (AudioFileError::unsupported, "Corrupt audio file (no sample rate or channels)", file);
    if (info.lengthInSamples <= 0)
        return audioFailure (AudioFileError::unsupported, "The audio file contains no samples", file);

    return info;
}

std::unique_ptr<juce::AudioFormatReader> createAudioFileReader (const juce::File& file)
{
    return openReader (file).first;
}

bool isStoreFileName (const juce::String& name)
{
    const auto stem = name.upToFirstOccurrenceOf (".", false, false);
    const auto extension = name.fromFirstOccurrenceOf (".", false, false);
    return stem.length() == 64 && stem.containsOnly ("0123456789abcdef") &&
           (extension == "wav" || extension == "aiff" || extension == "flac");
}

std::string audioFileIdentity (const juce::File& file)
{
    if (isStoreFileName (file.getFileName())) // named after its content (ADR-037)
        return file.getFileName().toStdString();
    return (file.getFullPathName() + "|" + juce::String (file.getSize()) + "|" +
            juce::String (file.getLastModificationTime().toMilliseconds()))
        .toStdString();
}

namespace
{
/** storeAudioFile() with the store's folder. Files only: runs on any thread. */
std::variant<StoredAudioFile, AudioFileFailure> storeInFolder (const juce::File& folder, const juce::File& source)
{
    if (const auto created = folder.createDirectory(); created.failed())
        return audioFailure (AudioFileError::ioError,
                             "Cannot create the audio folder: " + created.getErrorMessage().toStdString(), folder);

    // Copy first, then hash and probe the copy: the stored bytes are exactly the hashed and checked ones even if
    // the source changes meanwhile. The TemporaryFile destructor removes the copy unless it was renamed.
    juce::TemporaryFile temp (folder.getChildFile ("import.tmp"), juce::TemporaryFile::useHiddenFile);
    if (!source.copyFileTo (temp.getFile()))
        return audioFailure (AudioFileError::ioError, "Cannot copy the audio file into the project", folder);

    auto probed = probeAudioFile (temp.getFile());
    if (auto* problem = std::get_if<AudioFileFailure> (&probed))
    {
        problem->path = source.getFullPathName().toStdString();
        return *problem;
    }
    const auto info = std::get<AudioFileInfo> (probed);

    const auto hash = sha256Hex (temp.getFile());
    if (!hash)
        return audioFailure (AudioFileError::ioError, "Cannot read the copied audio file", temp.getFile());

    const auto name = *hash + "." + storeExtension (info.format);
    const auto target = folder.getChildFile (name);

    // Same name = same content (SHA-256), so an existing complete file is reused; anything else is replaced.
    // (Not TemporaryFile::overwriteTargetFileWithTemporary(): its target is the temp file's own "import.tmp".)
    if (!(target.existsAsFile() && target.getSize() == temp.getFile().getSize()) && !temp.getFile().moveFileTo (target))
        return audioFailure (AudioFileError::ioError, "Cannot store the audio file in the project", target);

    return StoredAudioFile{std::string (projectFiles::audioFolderName) + "/" + name.toStdString(), target, info};
}
} // namespace

std::variant<StoredAudioFile, AudioFileFailure> storeAudioFile (Project& project, const juce::File& source,
                                                                const WorkRunner& runFileWork)
{
    JUCE_ASSERT_MESSAGE_THREAD;

    const auto folder = project.audioRoot().getChildFile (projectFiles::audioFolderName);
    if (!runFileWork)
        return storeInFolder (folder, source);
    std::optional<std::variant<StoredAudioFile, AudioFileFailure>> stored;
    runFileWork ([&] { stored = storeInFolder (folder, source); });
    return std::move (*stored);
}

std::variant<StoredAudioFile, AudioFileFailure> storeRecordedAudioFile (Project& project, const juce::File& recorded,
                                                                        const WorkRunner& runFileWork)
{
    JUCE_ASSERT_MESSAGE_THREAD;

    const auto folder = project.audioRoot().getChildFile (projectFiles::audioFolderName);
    if (recorded.getParentDirectory() != folder)
    {
        // Recorded before the store moved (first save during the take): copy it into the new store.
        auto stored = storeAudioFile (project, recorded, runFileWork);
        if (std::holds_alternative<StoredAudioFile> (stored))
            recorded.deleteFile();
        return stored;
    }

    auto probed = probeAudioFile (recorded);
    if (auto* problem = std::get_if<AudioFileFailure> (&probed))
        return *problem;
    const auto info = std::get<AudioFileInfo> (probed);

    std::optional<juce::String> hash;
    const auto readFile = [&] { hash = sha256Hex (recorded); };
    if (runFileWork)
        runFileWork (readFile); // T-213
    else
        readFile();
    if (!hash)
        return audioFailure (AudioFileError::ioError, "Cannot read the recorded audio file", recorded);

    const auto name = *hash + "." + storeExtension (info.format);
    const auto target = folder.getChildFile (name);
    const StoredAudioFile result{std::string (projectFiles::audioFolderName) + "/" + name.toStdString(), target, info};

    if (target.existsAsFile() && target.getSize() == recorded.getSize())
    {
        recorded.deleteFile(); // same name = same content
        return result;
    }
    if (recorded.moveFileTo (target))
        return result;

    // The system refused the rename (e.g. the file is still open elsewhere on Windows): copy instead.
    if (!copyAtomically (recorded, target))
        return audioFailure (AudioFileError::ioError, "Cannot store the recorded audio file in the project", target);
    recorded.deleteFile();
    return result;
}

std::optional<AudioFileFailure> copyAudioStore (const juce::File& fromRoot, const juce::File& toRoot)
{
    JUCE_ASSERT_MESSAGE_THREAD;

    const auto fromFolder = fromRoot.getChildFile (projectFiles::audioFolderName);
    const auto toFolder = toRoot.getChildFile (projectFiles::audioFolderName);
    if (fromFolder == toFolder || !fromFolder.isDirectory())
        return std::nullopt;

    if (const auto created = toFolder.createDirectory(); created.failed())
        return audioFailure (AudioFileError::ioError,
                             "Cannot create the audio folder: " + created.getErrorMessage().toStdString(), toFolder);

    for (const auto& file : fromFolder.findChildFiles (juce::File::findFiles, false, "*"))
    {
        if (!isStoreFileName (file.getFileName()))
            continue;

        const auto target = toFolder.getChildFile (file.getFileName());
        if (target.existsAsFile() && target.getSize() == file.getSize())
            continue; // same name = same content

        if (!copyAtomically (file, target))
            return audioFailure (AudioFileError::ioError, "Cannot copy an audio file into the project folder", target);
    }
    return std::nullopt;
}

tracktion::WaveAudioClip* findAudioClip (tracktion::Edit& edit, std::string_view clipId)
{
    const auto wanted = juce::String::fromUTF8 (clipId.data(), static_cast<int> (clipId.size()));
    if (wanted.isEmpty())
        return nullptr;

    for (auto* track : arrangementTracks (edit))
        for (auto* clip : track->getClips())
            if (clip->itemID.toString() == wanted)
                return dynamic_cast<tracktion::WaveAudioClip*> (clip);

    return nullptr;
}

tracktion::WaveAudioClip::Ptr insertRecordedAudioClip (tracktion::AudioTrack& track, const juce::String& name,
                                                       const StoredAudioFile& stored, tracktion::TimeRange range)
{
    juce::ValueTree state (tracktion::IDs::AUDIOCLIP);
    state.setProperty (tracktion::IDs::source, juce::String (stored.relativePath), nullptr);

    auto* clip = tracktion::insertClipWithState (track, state, name, tracktion::TrackItem::Type::wave, {range, {}},
                                                 tracktion::DeleteExistingClips::yes, false);
    if (clip != nullptr)
        useTrackColour (*clip); // T-124
    return dynamic_cast<tracktion::WaveAudioClip*> (clip);
}

BeatSpan audioClipSpan (tracktion::Edit& edit, double startBeats, double lengthSeconds)
{
    const auto start = beatsToTime (edit, startBeats);
    const auto end = start + tracktion::TimeDuration::fromSeconds (lengthSeconds);
    return {startBeats, edit.tempoSequence.toBeats (end).inBeats()};
}

tracktion::WaveAudioClip::Ptr insertAudioClip (tracktion::AudioTrack& track, const juce::String& name,
                                               const StoredAudioFile& stored, double startBeats)
{
    auto& edit = track.edit;
    const auto start = beatsToTime (edit, startBeats);
    const tracktion::ClipPosition position{
        {start, start + tracktion::TimeDuration::fromSeconds (stored.info.lengthInSeconds())}, {}};

    // Built here instead of tracktion::insertWaveClip(), which stores an absolute path unless the Edit file exists.
    juce::ValueTree state (tracktion::IDs::AUDIOCLIP);
    state.setProperty (tracktion::IDs::source, juce::String (stored.relativePath), nullptr);

    auto* clip = tracktion::insertClipWithState (track, state, name, tracktion::TrackItem::Type::wave, position,
                                                 tracktion::DeleteExistingClips::no, false);
    if (clip != nullptr)
        useTrackColour (*clip); // T-124
    return dynamic_cast<tracktion::WaveAudioClip*> (clip);
}

schema::Clip toSchemaClip (tracktion::WaveAudioClip& clip)
{
    const auto span = clipSpan (clip);

    schema::Clip result;
    result.id = clip.itemID.toString().toStdString();
    if (auto* track = trackOf (clip))
        result.trackId = track->itemID.toString().toStdString();
    result.kind = schema::ClipKind::audio;
    result.name = clip.getName().toStdString();
    result.start = roundBeats (span.start);
    result.length = roundBeats (span.end - span.start);
    result.color = clipColourString (clip);
    result.muted = clip.isMuted();
    result.audioFile = clip.state.getProperty (tracktion::IDs::source).toString().toStdString();
    result.gainDb = clipGainDb (clip);
    const auto fades = fadeBeats (clip);
    result.fadeIn = roundBeats (fades.in);
    result.fadeOut = roundBeats (fades.out);
    result.offset = roundBeats (contentAtClipStart (clip));
    result.loop = toSchemaLoop (clip);
    result.warp = toSchemaWarp (clip);
    result.pitch = toSchemaPitch (clip);
    return result;
}
} // namespace vibe::model
