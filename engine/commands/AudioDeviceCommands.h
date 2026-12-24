#pragma once

namespace vibe::commands
{
class CommandDispatcher;

/** Registers audio.getDevices, audio.setDevice, midi.listInputs, midi.setInputEnabled (T-070) and
    midi.setInputController (T-190): engine device
    settings (vibe/audio/AudioDeviceSettings.h), not part of the project, not undoable. */
void registerAudioDeviceCommands (CommandDispatcher& dispatcher);
} // namespace vibe::commands
