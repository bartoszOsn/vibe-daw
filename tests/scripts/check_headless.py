#!/usr/bin/env python3
"""T-006 AC1: `vibe-engine --headless` starts and stays alive without an audio device or display,
then exits cleanly (exit code 0) on SIGTERM / SIGINT, and on SIGHUP (T-210) unless it was started to ignore it (nohup).

Usage: check_headless.py <path-to-vibe-engine> [--alive-seconds N]
Settings are written to a temporary HOME / XDG_CONFIG_HOME, never to the user's real config.
"""

import argparse
import os
import signal
import subprocess
import sys
import tempfile
import time

EXIT_TIMEOUT_S = 15.0


def run_once(exe: str, alive_seconds: float, sig: int, env: dict) -> bool:
    name = signal.Signals(sig).name
    print(f"--- {name}: starting {exe} --headless")
    proc = subprocess.Popen(
        # --port 0: an ephemeral RPC port, so parallel test runs never collide on the default port.
        [exe, "--headless", "--port", "0"],
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        env=env,
        text=True,
    )
    try:
        time.sleep(alive_seconds)
        code = proc.poll()
        if code is not None:
            out, _ = proc.communicate(timeout=5)
            print(out)
            print(f"FAIL: exited early with code {code} after < {alive_seconds} s")
            return False
        print(f"alive after {alive_seconds} s (pid {proc.pid})")

        if os.name == "nt":
            # Windows has no SIGTERM delivery to console apps; only liveness is checked there.
            proc.terminate()
            proc.communicate(timeout=EXIT_TIMEOUT_S)
            return True

        proc.send_signal(sig)
        try:
            out, _ = proc.communicate(timeout=EXIT_TIMEOUT_S)
        except subprocess.TimeoutExpired:
            proc.kill()
            out, _ = proc.communicate()
            print(out)
            print(f"FAIL: did not exit within {EXIT_TIMEOUT_S} s after {name}")
            return False

        print(out, end="")
        if proc.returncode != 0:
            print(f"FAIL: exit code {proc.returncode} after {name}, expected 0")
            return False
        if "headless engine running" not in out:
            print("FAIL: startup message missing")
            return False
        print(f"OK: clean exit (0) after {name}")
        return True
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.communicate()


def check_nohup(exe: str, alive_seconds: float, env: dict) -> bool:
    """T-210: an engine started with SIGHUP ignored survives it, and still exits cleanly on SIGTERM."""
    previous = signal.signal(signal.SIGHUP, signal.SIG_IGN)  # inherited by the engine
    try:
        proc = subprocess.Popen(
            [exe, "--headless", "--port", "0"], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, env=env, text=True
        )
    finally:
        signal.signal(signal.SIGHUP, previous)
    try:
        assert proc.stdout is not None
        for line in proc.stdout:
            if line.startswith("VIBE_RPC_PORT="):
                break
        proc.send_signal(signal.SIGHUP)
        time.sleep(alive_seconds)
        if proc.poll() is not None:
            print(f"FAIL: SIGHUP ended an engine started with nohup (code {proc.returncode})")
            return False
        proc.terminate()
        proc.communicate(timeout=EXIT_TIMEOUT_S)
        print(f"nohup: survived SIGHUP, exit code {proc.returncode} after SIGTERM")
        return proc.returncode == 0
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.communicate()


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("exe")
    parser.add_argument("--alive-seconds", type=float, default=2.0)
    args = parser.parse_args()

    with tempfile.TemporaryDirectory(prefix="vibe-headless-") as home:
        env = dict(os.environ)
        env["HOME"] = home
        env["XDG_CONFIG_HOME"] = os.path.join(home, ".config")
        env["APPDATA"] = os.path.join(home, "AppData")
        for name in ("TMPDIR", "TMP", "TEMP"):  # T-018: temp files stay in this folder too
            env[name] = home
        env.pop("DISPLAY", None)  # prove no display is needed

        signals = [signal.SIGTERM]
        if os.name != "nt":
            signals += [signal.SIGINT, signal.SIGHUP]
            signal.signal(signal.SIGHUP, signal.SIG_DFL)  # in case the tests themselves run under nohup
        ok = all(run_once(args.exe, args.alive_seconds, s, env) for s in signals)
        if os.name != "nt":
            ok = ok and check_nohup(args.exe, 1.0, env)

    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
