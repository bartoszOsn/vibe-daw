#!/usr/bin/env python3
"""T-117 AC2: checks that the vendored Steinberg ASIO SDK files in third_party/asiosdk/ are byte-identical to the
pinned SDK zip.

Usage: python3 -I scripts/check-asio-sdk.py ASIO-SDK_2.3.5_2026-12-10.zip

Verifies the zip's SHA-256 first, then compares every vendored file with its counterpart in the zip (read in memory,
nothing is extracted). Exit 0 if all match, 1 otherwise. The zip is untrusted input: only the named members are read.
"""
from __future__ import annotations

import hashlib
import sys
import zipfile
from pathlib import Path

SDK_VERSION = "2.3.5"
SDK_URL = "https://download.steinberg.net/sdk_downloads/ASIO-SDK_2.3.5_2026-12-10.zip"
SDK_SHA256 = "ef5c3d2d6ce0ee83adfd90dad9fc1c77a7e0e82e46218312ff610919503d8da6"

# Vendored file (relative to third_party/asiosdk/) -> member of the zip.
VENDORED = {
    "common/asio.h": "ASIOSDK/common/asio.h",
    "common/asiosys.h": "ASIOSDK/common/asiosys.h",
    "common/iasiodrv.h": "ASIOSDK/common/iasiodrv.h",
    "LICENSE.txt": "ASIOSDK/LICENSE.txt",
}

SDK_DIR = Path(__file__).resolve().parent.parent / "third_party" / "asiosdk"


def sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1 << 20), b""):
            digest.update(chunk)
    return digest.hexdigest()


def main(argv: list[str]) -> int:
    if len(argv) != 2:
        print(__doc__.strip().splitlines()[2], file=sys.stderr)
        return 2
    zip_path = Path(argv[1])
    actual = sha256(zip_path)
    if actual != SDK_SHA256:
        print(f"FAIL {zip_path}: SHA-256 {actual}, expected {SDK_SHA256} (ASIO SDK {SDK_VERSION}, {SDK_URL})")
        return 1
    print(f"ok   {zip_path}: SHA-256 {actual} (ASIO SDK {SDK_VERSION})")

    failures = 0
    with zipfile.ZipFile(zip_path) as archive:
        for local, member in VENDORED.items():
            vendored = SDK_DIR / local
            try:
                expected = archive.read(member)
            except KeyError:
                print(f"FAIL {member} is not in the zip")
                failures += 1
                continue
            if not vendored.is_file():
                print(f"FAIL third_party/asiosdk/{local} is missing")
                failures += 1
            elif vendored.read_bytes() != expected:
                print(f"FAIL third_party/asiosdk/{local} differs from {member}")
                failures += 1
            else:
                print(f"ok   third_party/asiosdk/{local} == {member} ({len(expected)} bytes)")

    # Nothing else may be vendored from the SDK without being listed (and checked) here.
    ours = {"README.md", "ASIO-SDK-SOURCE.txt", "include/iasiodrv.h"}
    for path in sorted(p for p in SDK_DIR.rglob("*") if p.is_file()):
        relative = path.relative_to(SDK_DIR).as_posix()
        if relative not in VENDORED and relative not in ours:
            print(f"FAIL third_party/asiosdk/{relative} is not checked by this script")
            failures += 1

    print("PASS" if failures == 0 else f"{failures} failure(s)")
    return 0 if failures == 0 else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))
