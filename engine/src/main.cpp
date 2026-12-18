// vibe-engine: console entry point. Headless mode, RPC etc. are added by later tasks.

#include "vibe/EngineInfo.h"

#include <iostream>
#include <string_view>

namespace
{
void printUsage()
{
    std::cout << "Usage: vibe-engine [--version] [--help]\n";
}
} // namespace

int main (int argc, char* argv[])
{
    for (int i = 1; i < argc; ++i)
    {
        const std::string_view arg (argv[i]);

        if (arg == "--version" || arg == "-v")
        {
            std::cout << "vibe-engine " << vibe::versionString() << "\n" << vibe::dependencyVersions() << "\n";
            return 0;
        }

        if (arg == "--help" || arg == "-h")
        {
            printUsage();
            return 0;
        }

        std::cerr << "vibe-engine: unknown argument '" << arg << "'\n";
        printUsage();
        return 2;
    }

    printUsage();
    return 0;
}
