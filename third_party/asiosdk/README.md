# Steinberg ASIO SDK headers (T-117)

The headers JUCE 8's ASIO device type (`juce_audio_devices/native/juce_ASIO_windows.cpp`, enabled with `JUCE_ASIO=1`)
needs, vendored from the official Steinberg ASIO SDK. Used by the **Windows** build only; Linux and macOS never see
them (`engine/CMakeLists.txt`).

| | |
|---|---|
| SDK version | 2.3.5 (`ASIO-SDK_2.3.5_2026-12-10.zip`) |
| URL | https://download.steinberg.net/sdk_downloads/ASIO-SDK_2.3.5_2026-12-10.zip |
| SHA-256 of the zip | `ef5c3d2d6ce0ee83adfd90dad9fc1c77a7e0e82e46218312ff610919503d8da6` |
| Licence | Dual: proprietary Steinberg ASIO License **or GPLv3**. Vibe DAW (GPLv3) uses the **GPLv3** option. |

## Files

| File here | From the zip | Modified |
|---|---|---|
| `common/asio.h` | `ASIOSDK/common/asio.h` | no (byte-identical, CRLF line endings kept) |
| `common/asiosys.h` | `ASIOSDK/common/asiosys.h` | no |
| `common/iasiodrv.h` | `ASIOSDK/common/iasiodrv.h` | no |
| `LICENSE.txt` | `ASIOSDK/LICENSE.txt` (the SDK's top-level licence, which the headers refer to) | no |
| `include/iasiodrv.h` | — Vibe DAW wrapper (GPLv3), the only folder on the include path | — |
| `ASIO-SDK-SOURCE.txt` | — Vibe DAW notice shipped in the Windows app's `licenses/` | — |

JUCE only uses `iasiodrv.h`, which includes `asiosys.h` and `asio.h`. Nothing else from the SDK (host/driver
samples, `asiolist`, documentation, logo artwork) is vendored or compiled.

`include/iasiodrv.h` exists because SDK 2.3.5 declares `ASIOInt32` as `int32_t` (`int` on MSVC) while JUCE 8 still
passes `long` everywhere (as earlier SDKs declared it); on Windows both are 32-bit signed integers with the same ABI,
so the wrapper makes `ASIOInt32` a `long` while including the unmodified SDK headers (see the comment in the file).

`.gitattributes` marks `common/*` and `LICENSE.txt` as `-text`, so Git never changes their bytes (CRLF).

## Checking the copies

```sh
python3 -I scripts/check-asio-sdk.py /path/to/ASIO-SDK_2.3.5_2026-12-10.zip
```

checks the zip's SHA-256 and that every vendored file is byte-identical to its counterpart in the zip (exit 0), and
fails otherwise. CI does not download the SDK.

## Licence and trademark

- The Windows desktop app ships `licenses/ASIO-SDK-LICENSE.txt` (this `LICENSE.txt`), `licenses/ASIO-SDK-GPL-3.0.txt`
  (the GPLv3 text) and `licenses/ASIO-SDK-SOURCE.txt` (version, URL, hash, files, GPLv3 option); see
  `docs/THIRD_PARTY.md`.
- "ASIO" is a trademark of Steinberg Media Technologies GmbH. Vibe DAW uses the name only descriptively, as the name
  of the driver type in the audio settings (JUCE's type name), and does not use the ASIO logo; the SDK's logo
  artwork is not vendored.

## Updating

Copy the same files from the new zip unchanged, update the version, URL and SHA-256 here, in `ASIO-SDK-SOURCE.txt`,
in `scripts/check-asio-sdk.py` and in `docs/THIRD_PARTY.md`, run the check script, and check whether the wrapper is
still needed (JUCE may switch to `ASIOInt32`).
