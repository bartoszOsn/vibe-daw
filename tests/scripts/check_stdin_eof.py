#!/usr/bin/env python3
"""T-010: `vibe-engine --headless --exit-on-stdin-eof` exits cleanly (code 0) when stdin reaches EOF,
which is how the MCP server's spawned engine follows its parent when the parent dies.

Usage: check_stdin_eof.py <path-to-vibe-engine>
"""

import os
import subprocess
import sys
import tempfile
import threading
import time

EXIT_TIMEOUT_S = 10.0


def main() -> int:
    exe = sys.argv[1]
    with tempfile.TemporaryDirectory(prefix="vibe-stdin-eof-") as home:
        env = dict(os.environ)
        env["HOME"] = home
        env["XDG_CONFIG_HOME"] = os.path.join(home, ".config")
        env["APPDATA"] = os.path.join(home, "AppData")
        for name in ("TMPDIR", "TMP", "TEMP"):  # T-018: temp files stay in this folder too
            env[name] = home
        env.pop("DISPLAY", None)
        proc = subprocess.Popen(
            [exe, "--headless", "--port", "0", "--exit-on-stdin-eof"],
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            env=env,
            text=True,
        )
        try:
            assert proc.stdout is not None and proc.stdin is not None
            line = ""
            while not line.startswith("VIBE_RPC_PORT="):
                line = proc.stdout.readline()
                if not line:
                    print(f"FAIL: engine exited before listening (code {proc.wait()})")
                    return 1
            # Drain the rest of stdout on a thread so the engine never blocks on a full pipe and we can
            # wait for exit with a timeout. (communicate() must not be used here: it flushes stdin, which
            # we close ourselves to signal EOF, and raises "I/O operation on closed file".)
            rest: list[str] = []
            reader = threading.Thread(target=lambda: rest.extend(proc.stdout), daemon=True)
            reader.start()
            # Input other than EOF is ignored.
            proc.stdin.write("hello\n")
            proc.stdin.flush()
            time.sleep(0.5)
            if proc.poll() is not None:
                print(f"FAIL: engine exited on stdin data (code {proc.returncode})")
                return 1
            start = time.monotonic()
            proc.stdin.close()
            try:
                proc.wait(timeout=EXIT_TIMEOUT_S)
            except subprocess.TimeoutExpired:
                print(f"FAIL: engine still running {EXIT_TIMEOUT_S} s after stdin EOF")
                return 1
            elapsed = time.monotonic() - start
            reader.join(timeout=EXIT_TIMEOUT_S)  # the pipe hits EOF once the engine has exited
            out = "".join(rest)
            print(out, end="")
            if proc.returncode != 0:
                print(f"FAIL: exit code {proc.returncode} after stdin EOF, expected 0")
                return 1
            if "stdin closed" not in out:
                print("FAIL: shutdown message missing")
                return 1
            print(f"OK: clean exit (0) {elapsed:.2f} s after stdin EOF")
            return 0
        finally:
            if proc.poll() is None:
                proc.kill()
                proc.wait()
            for stream in (proc.stdin, proc.stdout):
                if stream is not None:
                    try:
                        stream.close()
                    except OSError:
                        pass

if __name__ == "__main__":
    sys.exit(main())
