#include "vibe/analysis/AnalysisOutputs.h"

namespace vibe::analysis
{
AnalysisOutputs::AnalysisOutputs (const juce::File& parent)
    : path (parent.getChildFile ("vibe-analysis-" + juce::Uuid().toString()))
{
}

AnalysisOutputs::~AnalysisOutputs()
{
    // Only ever our own private folder (a fresh UUID name).
    if (path.isDirectory())
        path.deleteRecursively();
}

bool AnalysisOutputs::ensureFolder()
{
    return path.isDirectory() || path.createDirectory().wasOk();
}

juce::File AnalysisOutputs::write (const juce::MemoryBlock& data, const juce::String& stem,
                                   const juce::String& extension)
{
    if (!ensureFolder())
        return {};

    const auto file = path.getChildFile (stem + "-" + juce::String (++counter) + "." + extension);
    if (!file.replaceWithData (data.getData(), data.getSize()))
    {
        file.deleteFile();
        return {};
    }

    written.push_back (file);
    while (written.size() > static_cast<std::size_t> (maxKeptFiles))
    {
        written.front().deleteFile();
        written.pop_front();
    }
    return file;
}
} // namespace vibe::analysis
