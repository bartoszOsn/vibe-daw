#pragma once

#include "vibe/EngineHost.h"
#include "vibe/commands/CommandDispatcher.h"

namespace vibe::commands
{
/**
    T-069: test-only commands of `vibe-engine --headless`. They are custom commands (CommandDispatcher::
    registerCustomCommand), not schema commands: they never appear in the generated UI/MCP types, the UI or the MCP
    tools.

    - `test.getDevices` (always registered by the headless engine; read-only, no project needed): the engine's audio
      device types with their devices, the open audio device with its input/output channels, Tracktion's audio
      (wave) inputs and MIDI inputs, and, with `--test-devices`, the test audio input file, the current stream
      sample of the test device (streamSample: the start of its current block), the test MIDI input's counters
      (delivered, dropped, discarded: T-070, events of a device stream that restarted or stopped before they were
      due) and tracktionStreamOffset (Tracktion's
      global stream time of device stream sample n is (n - tracktionStreamOffset) / sampleRate; the input plays file
      sample n mod length at device stream sample n). Lets integration tests check which devices exist with and without
   the flag.
    - `test.injectMidi` (only with `--test-devices`; mutates: false, it changes neither the project nor settings):
      params {events: [{sampleTime: integer, bytes: [1-8 integers]}], relative?: boolean, port?: string (the name of a
      `--test-midi-port`, T-190)}; queues the events on the
      virtual MIDI input "Vibe Test MIDI In" (audio::TestMidiInput). sampleTime is a stream sample of the test audio
      device (see test.getDevices streamSample), or an offset from the current block start with relative: true.
      Result {queued, referenceSample}. Fails with invalid_params for a malformed event, not_supported when the test
      device is not streaming (relative) or the queue is full.

    `host` must outlive the dispatcher.
*/
void registerTestDeviceCommands (CommandDispatcher& dispatcher, EngineHost& host);
} // namespace vibe::commands
