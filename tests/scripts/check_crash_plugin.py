#!/usr/bin/env python3
"""T-038: VibeTestCrash crashes when it is instantiated, and only in a child process.

JUCE's VST3 manifest helper (juce_vst3_helper, built with the test plugins) loads a VST3 bundle and
instantiates its classes to write moduleinfo.json. As a control it must succeed on VibeTestGain; on
VibeTestCrash it must die from a crash (a POSIX signal, or an access violation on Windows), not exit
normally and not hang.

Usage: check_crash_plugin.py <juce_vst3_helper> <VibeTestGain.vst3> <VibeTestCrash.vst3>
"""

import os
import subprocess
import sys
import tempfile

TIMEOUT_S = 60.0
WINDOWS_ACCESS_VIOLATION = 0xC0000005


def suppress_windows_crash_dialogs() -> None:
    """Child processes inherit the error mode: no Windows Error Reporting dialog that could hang CI."""
    if os.name == "nt":
        import ctypes

        sem_failcriticalerrors, sem_nogpfaulterrorbox, sem_noopenfileerrorbox = 0x0001, 0x0002, 0x8000
        ctypes.windll.kernel32.SetErrorMode(sem_failcriticalerrors | sem_nogpfaulterrorbox | sem_noopenfileerrorbox)


def run_helper(helper: str, bundle: str, output: str) -> int:
    proc = subprocess.run(
        [helper, "-create", "-version", "0.1.0", "-path", bundle, "-output", output],
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
        timeout=TIMEOUT_S,
        check=False,
    )
    print(f"{os.path.basename(bundle)}: exit code {proc.returncode}")
    if proc.stdout:
        print(proc.stdout.rstrip())
    return proc.returncode


def is_crash(returncode: int) -> bool:
    if os.name == "nt":
        return (returncode & 0xFFFFFFFF) == WINDOWS_ACCESS_VIOLATION
    return returncode < 0  # killed by a signal (SIGSEGV; SIGABRT from the fallback)


def main() -> int:
    helper, gain_bundle, crash_bundle = sys.argv[1:4]
    for bundle in (gain_bundle, crash_bundle):
        if not os.path.isdir(bundle):
            print(f"FAIL: bundle not found: {bundle}")
            return 1
    suppress_windows_crash_dialogs()
    with tempfile.TemporaryDirectory(prefix="vibe-crash-plugin-") as tmp:
        code = run_helper(helper, gain_bundle, os.path.join(tmp, "gain.json"))
        if code != 0 or not os.path.isfile(os.path.join(tmp, "gain.json")):
            print("FAIL: the helper could not load VibeTestGain (control)")
            return 1
        code = run_helper(helper, crash_bundle, os.path.join(tmp, "crash.json"))
        if not is_crash(code):
            print(f"FAIL: VibeTestCrash did not crash its host process (exit code {code})")
            return 1
    print("OK: VibeTestCrash crashed its child host process; this process is unaffected")
    return 0


if __name__ == "__main__":
    sys.exit(main())
