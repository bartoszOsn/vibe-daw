#pragma once

#include "vibe/commands/CommandDispatcher.h"
#include "vibe/samples/SampleReading.h"

#include <string>

namespace vibe::commands
{
/** `file` as an absolute path (samples.*). Only the syntax is checked: a look at the disk could block on a network
    drive. Throws invalid_params for `param`. */
[[nodiscard]] juce::File requireAbsolutePath (const std::string& path, const std::string& param);

/** T-149: what the caller of the current command wants to read. Any file with full access. With read access only files
    in the user's sample folders: permission_denied here if the path is not even written like one; the links in it are
    followed when it is opened (samples::openAudioFile). */
[[nodiscard]] samples::FileRequest requireReadableFile (CommandContext& context, const std::string& path);

/** The error of a command for a file that could not be read. */
[[noreturn]] void failToRead (const samples::ReadFailure& failure, const juce::File& file);
} // namespace vibe::commands
