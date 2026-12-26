#pragma once

#include "vibe/model/AudioFiles.h"

#include <tracktion_engine/tracktion_engine.h>

#include <memory>
#include <optional>
#include <vector>

namespace vibe::model
{
/**
    Joining clips (T-121, docs/decisions/T-121.md): several clips of one track become one that sounds the same.

    The joined clip is always a new one. It gets the name and colour of the first clip and is muted if all of them are;
   it then has the content of the muted clips. Otherwise nothing of a muted clip is in it.

    All functions take the clips in song order (inSongOrder()), at least two, all of one kind on one track. Like the
    helpers in Clips.h, mutating functions record their changes in the Edit's UndoManager and do not validate their
    arguments (command handlers do). Message thread only.
*/

/** Most notes a join writes: a short loop over a long time would otherwise give millions. */
inline constexpr std::size_t maxJoinedNotes = 20000;

/** `clips` by start, then id. */
[[nodiscard]] std::vector<tracktion::Clip::Ptr> inSongOrder (std::vector<tracktion::Clip::Ptr> clips);

/** From the first start to the last end. */
[[nodiscard]] tracktion::TimeRange joinedRange (const std::vector<tracktion::Clip::Ptr>& clips);

[[nodiscard]] bool areAllMuted (const std::vector<tracktion::Clip::Ptr>& clips);

/** One detached NOTE state for each note that is heard, by start and pitch, with new ids; positions in beats from the
    first clip's start. Repeats of loops are written out. nullopt if there are more than `maxNotes`. */
[[nodiscard]] std::optional<std::vector<juce::ValueTree>> joinedNotes (const std::vector<tracktion::Clip::Ptr>& clips,
                                                                       std::size_t maxNotes = maxJoinedNotes);

/** Replaces MIDI clips with one that has `notes` (joinedNotes()). nullptr if Tracktion refused. */
tracktion::Clip::Ptr replaceWithMidiClip (const std::vector<tracktion::Clip::Ptr>& clips,
                                          const std::vector<juce::ValueTree>& notes);

/** True if the audio clips play on from each other: one file with the same settings, no gap and no fade between them.
 */
[[nodiscard]] bool isSeamless (const std::vector<tracktion::Clip::Ptr>& clips);

/** Replaces seamless audio clips with one that plays the same file over the whole range. nullptr if Tracktion refused.
 */
tracktion::Clip::Ptr replaceWithLongerClip (const std::vector<tracktion::Clip::Ptr>& clips);

/** The name of a file in a project's audio folder that a join renders into; the file is deleted with this object unless
    the store has moved it. A juce::InterProcessLock with the file's name is held meanwhile, so that other engines can
    tell a file in use from one that a crashed engine left (deleteAbandonedJoinFiles()). */
class JoinRenderFile final
{
public:
    explicit JoinRenderFile (const juce::File& audioFolder);
    ~JoinRenderFile();
    JoinRenderFile (const JoinRenderFile&) = delete;
    JoinRenderFile& operator= (const JoinRenderFile&) = delete;

    const juce::File file;

private:
    std::unique_ptr<juce::InterProcessLock> lock;
};

/** True if the file's name has exactly the form that JoinRenderFile gives: join-<process id>-<32 hex digits>.wav. */
[[nodiscard]] bool isJoinRenderFile (const juce::File& file);

/** Deletes what crashed engines left of their joins in the audio folder of a project (when it is opened).
    Files with other names stay, also join-verse.wav: they are the user's. */
void deleteAbandonedJoinFiles (const juce::File& audioFolder);

/** The same for all projects that were never saved (at the start of the engine). */
void deleteAbandonedJoinFilesOfUnsavedProjects();

/** Replaces audio clips with one that plays `stored`, whose first `offset` lies before the joined range. If one of the
    clips is warped, so is the new one: the tempo of its file is the project's now. nullptr if Tracktion refused. */
tracktion::Clip::Ptr replaceWithRenderedClip (const std::vector<tracktion::Clip::Ptr>& clips,
                                              const StoredAudioFile& stored, tracktion::TimeDuration offset);
} // namespace vibe::model
