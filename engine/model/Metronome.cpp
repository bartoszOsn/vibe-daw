#include "vibe/model/Metronome.h"

#include <algorithm>
#include <cmath>

namespace vibe::model
{
namespace
{
juce::ValueTree clickTree (tracktion::Edit& edit)
{
    return edit.state.getOrCreateChildWithName (tracktion::IDs::CLICKTRACK, nullptr);
}

double clampLevelDb (double levelDb)
{
    if (!std::isfinite (levelDb))
        return defaultMetronomeLevelDb;
    return std::clamp (levelDb, minMetronomeLevelDb, maxMetronomeLevelDb);
}

int clampCountIn (std::int64_t bars)
{
    return static_cast<int> (std::clamp<std::int64_t> (bars, 0, maxCountInBars));
}

float gainOf (double levelDb)
{
    return static_cast<float> (juce::Decibels::decibelsToGain (levelDb));
}
} // namespace

const juce::Identifier& levelDbProperty()
{
    static const juce::Identifier id ("vibeLevelDb");
    return id;
}

const juce::Identifier& countInBarsProperty()
{
    static const juce::Identifier id ("vibeCountInBars");
    return id;
}

schema::Metronome defaultMetronome()
{
    schema::Metronome metronome;
    metronome.enabled = false;
    metronome.countInBars = 0;
    metronome.levelDb = defaultMetronomeLevelDb;
    return metronome;
}

schema::Metronome metronomeOf (tracktion::Edit& edit)
{
    const auto tree = clickTree (edit);

    schema::Metronome metronome;
    metronome.enabled = edit.clickTrackEnabled.get();
    metronome.countInBars =
        tree.hasProperty (countInBarsProperty()) ? clampCountIn (static_cast<int> (tree[countInBarsProperty()])) : 0;
    // Without Vibe's property (a project saved before T-072) the default level, not Tracktion's `level`: Vibe had no
    // click before, so that gain was only seeded from Tracktion's engine-wide last click level (0.6 = -4.44 dB).
    metronome.levelDb = tree.hasProperty (levelDbProperty())
                            ? clampLevelDb (static_cast<double> (tree[levelDbProperty()]))
                            : defaultMetronomeLevelDb;
    return metronome;
}

void setMetronome (tracktion::Edit& edit, const schema::Metronome& metronome)
{
    auto tree = clickTree (edit);
    const auto levelDb = clampLevelDb (metronome.levelDb);

    // CachedValues of Edit::initialiseClickTrack() refer to this tree without an UndoManager.
    edit.clickTrackEnabled = metronome.enabled;
    // Not Edit::setClickTrackVolume(): it also writes the engine-wide "last click level" setting.
    edit.clickTrackGain = gainOf (levelDb);
    tree.setProperty (levelDbProperty(), levelDb, nullptr);
    tree.setProperty (countInBarsProperty(), clampCountIn (metronome.countInBars), nullptr);
}

void initialiseMetronome (tracktion::Edit& edit)
{
    edit.clickTrackEmphasiseBars = true;  // accent on the first beat of each bar
    edit.clickTrackRecordingOnly = false; // click during playback too
    // The default audio output; an empty device name selects it (Edit::isClickTrackDevice).
    clickTree (edit).removeProperty (tracktion::IDs::outputDevice, nullptr);

    // Fills in the Vibe properties (defaults for projects saved before T-072) and keeps the gain in step.
    setMetronome (edit, metronomeOf (edit));
}

void applyCountIn (tracktion::Edit& edit)
{
    using CountIn = tracktion::Edit::CountIn;
    const auto bars = metronomeOf (edit).countInBars;
    edit.setCountInMode (bars == 0 ? CountIn::none : bars == 1 ? CountIn::oneBar : CountIn::twoBar);
}

void resetCountIn (tracktion::Engine& engine)
{
    // What Edit::setCountInMode (CountIn::none) writes; needs no Edit (engine start).
    engine.getPropertyStorage().setProperty (tracktion::SettingID::countInMode,
                                             static_cast<int> (tracktion::Edit::CountIn::none));
}

ScopedCountIn::ScopedCountIn (tracktion::Edit& editToCountIn)
    : edit (editToCountIn)
{
    applyCountIn (edit);
}

ScopedCountIn::~ScopedCountIn()
{
    resetCountIn (edit.engine);
}
} // namespace vibe::model
