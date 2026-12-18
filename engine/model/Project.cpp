#include "vibe/model/Project.h"

namespace vibe::model
{
std::unique_ptr<Project> Project::createEmpty (tracktion::Engine& engine, const ProjectSettings& settings)
{
    JUCE_ASSERT_MESSAGE_THREAD

    const auto id = tracktion::ProjectItemID::createNewID (0);

    tracktion::Edit::Options options{engine, tracktion::loadEditFromFile (engine, {}, id), id};
    options.role = tracktion::Edit::forEditing;
    options.numAudioTracks = 0; // an empty project has no tracks

    auto edit = tracktion::Edit::createEdit (std::move (options));

    auto& tempoSequence = edit->tempoSequence;
    tempoSequence.getTempo (0)->setBpm (settings.tempoBpm);
    auto* timeSig = tempoSequence.getTimeSig (0);
    timeSig->numerator = settings.timeSignatureNumerator;
    timeSig->denominator = settings.timeSignatureDenominator;

    // Tracktion creates some Edit-level state lazily (e.g. the scene list, when the first audio track
    // initialises). Created inside an undo transaction it breaks undoing that transaction (JUCE asserts
    // in AddOrRemoveChildAction::undo), so materialise it now, outside the undo history.
    edit->getSceneList();

    // Creating and initialising the project is not an undoable step.
    edit->getUndoManager().clearUndoHistory();

    return std::make_unique<Project> (std::move (edit));
}

Project::Project (std::unique_ptr<tracktion::Edit> edit)
    : trackEdit (std::move (edit))
{
}

Project::~Project()
{
    JUCE_ASSERT_MESSAGE_THREAD;
}

schema::Project Project::snapshot() const
{
    auto& editRef = const_cast<tracktion::Edit&> (*trackEdit); // Tracktion's accessors are not const

    schema::Project result;
    const auto& tempoSequence = editRef.tempoSequence;
    result.tempoBpm = tempoSequence.getTempo (0)->getBpm();

    const auto* timeSig = tempoSequence.getTimeSig (0);
    result.timeSignature.numerator = timeSig->numerator.get();
    result.timeSignature.denominator = timeSig->denominator.get();

    // Arrangement order. MIDI and audio tracks are both tracktion::AudioTrack; until track kinds
    // are introduced (T-009) every track reports "audio".
    for (auto* track : tracktion::getAudioTracks (editRef))
    {
        schema::Track entry;
        entry.id = track->itemID.toString().toStdString();
        entry.name = track->getName().toStdString();
        entry.kind = schema::TrackKind::audio;
        result.tracks.push_back (std::move (entry));
    }

    if (projectFolder != juce::File{})
    {
        result.path = projectFolder.getFullPathName().toStdString();
        result.name = projectFolder.getFileNameWithoutExtension().toStdString();
    }

    return result;
}
} // namespace vibe::model
