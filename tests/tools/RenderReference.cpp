// vibe-render-reference: test helper for T-089 AC1 (tests/rpc/test_render.py).
//
//   vibe-render-reference <project folder .vibe> <out.wav> <start beats> <end beats> <sample rate>
//
// Opens a saved project and renders it with vibe::renderToWav (the Edit overload, ADR-012) directly, without the
// command layer, so the RPC test can compare `project.render` of a live engine with the library render of the
// same Edit. Exit code 0 on success; errors go to stderr.
//
// Arguments are taken as Unicode on every platform (wmain on Windows, where char argv is in the ANSI code page;
// UTF-8 argv elsewhere), so non-ASCII paths work.

#include "vibe/EngineHost.h"
#include "vibe/analysis/OfflineRender.h"
#include "vibe/model/Project.h"
#include "vibe/model/ProjectFile.h"
#include "vibe/model/StretchedAudio.h"

#include <iostream>
#include <limits>
#include <string>
#include <variant>

namespace
{
int run (const juce::StringArray& args)
{
    if (args.size() != 5)
    {
        std::cerr << "usage: vibe-render-reference <project.vibe> <out.wav> <startBeats> <endBeats> <sampleRate>\n";
        return 2;
    }

    const juce::File folder (args[0]);
    const juce::File destination (args[1]);
    const auto startBeats = std::stod (args[2].toStdString());
    const auto endBeats = std::stod (args[3].toStdString());
    const auto sampleRate = std::stod (args[4].toStdString());

    const juce::ScopedJuceInitialiser_GUI juceInit;

    const juce::File settings = juce::File::getSpecialLocation (juce::File::tempDirectory)
                                    .getNonexistentChildFile ("vibe-render-reference-", {}, false);
    settings.createDirectory();

    int exitCode = 0;
    {
        vibe::EngineHostOptions options;
        options.applicationName = "VibeRenderReference";
        options.settingsDirectory = settings;
        vibe::EngineHost host (options);
        vibe::stretchedAudioCache (host.engine())->setWaitLimitSeconds (std::numeric_limits<double>::infinity());

        auto opened = vibe::model::openProject (host.engine(), folder);
        if (const auto* problem = std::get_if<vibe::model::ProjectFileFailure> (&opened))
        {
            std::cerr << "cannot open " << folder.getFullPathName() << ": " << problem->message << "\n";
            exitCode = 1;
        }
        else
        {
            auto& project = *std::get<std::unique_ptr<vibe::model::Project>> (opened);
            auto& edit = project.edit();
            const tracktion::TimeRange range (
                edit.tempoSequence.toTime (tracktion::BeatPosition::fromBeats (startBeats)),
                edit.tempoSequence.toTime (tracktion::BeatPosition::fromBeats (endBeats)));
            vibe::RenderOptions renderOptions;
            renderOptions.sampleRate = sampleRate;
            const auto result = vibe::renderToWav (edit, range, destination, renderOptions);
            if (!result.ok)
            {
                std::cerr << "render failed: " << result.error << "\n";
                exitCode = 1;
            }
        }
    }

    settings.deleteRecursively();
    return exitCode;
}

int runGuarded (const juce::StringArray& args)
{
    try
    {
        return run (args);
    }
    catch (const std::exception& error)
    {
        std::cerr << "vibe-render-reference: " << error.what() << "\n";
        return 1;
    }
}
} // namespace

#if JUCE_WINDOWS
int wmain (int argc, wchar_t* argv[])
{
    juce::StringArray args;
    for (int i = 1; i < argc; ++i)
        args.add (juce::String (argv[i]));
    return runGuarded (args);
}
#else
int main (int argc, char* argv[])
{
    juce::StringArray args;
    for (int i = 1; i < argc; ++i)
        args.add (juce::String::fromUTF8 (argv[i]));
    return runGuarded (args);
}
#endif
