// VibeTestCrash: a VST3 that crashes when it is instantiated (T-038). Only for plugin scan robustness
// tests, which must load it in a child process (never in the test runner or the engine process itself).
// Its VST3 manifest step is disabled (tests/plugins/CMakeLists.txt), so the build never loads it either.

#include <juce_audio_processors/juce_audio_processors.h>

#include <cstdlib>

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    // A real access violation / SIGSEGV, like a buggy plugin. The volatile pointer keeps the compiler from
    // reasoning the write away; std::abort() is the fallback if the platform somehow survives it.
    volatile int* volatile nowhere = nullptr;
    *nowhere = 0x7e57;
    std::abort();
}
