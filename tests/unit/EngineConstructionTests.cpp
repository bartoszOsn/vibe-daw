#include <catch2/catch_test_macros.hpp>

#include <tracktion_engine/tracktion_engine.h>

#include <memory>

namespace
{
// Headless test behaviour: never open an audio/MIDI device.
struct HeadlessEngineBehaviour final : tracktion::EngineBehaviour
{
    bool autoInitialiseDeviceManager() override { return false; }
};
} // namespace

TEST_CASE ("T-002 AC1 tracktion::Engine constructs headlessly", "[engine][headless]")
{
    const juce::ScopedJuceInitialiser_GUI juceInit;

    auto engine =
        std::make_unique<tracktion::Engine> ("VibeDAWTests", nullptr, std::make_unique<HeadlessEngineBehaviour>());

    REQUIRE (engine != nullptr);

    {
        auto edit = tracktion::Edit::createSingleTrackEdit (*engine);
        REQUIRE (edit != nullptr);
        CHECK (tracktion::getAudioTracks (*edit).size() == 1);
    }

    engine.reset();
}
