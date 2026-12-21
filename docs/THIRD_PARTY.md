# Third-party code with licence obligations

Vibe DAW is GPLv3. Every dependency is GPLv3-compatible (CLAUDE.md rule 7); all of them are pinned in
`cmake/Dependencies.cmake` (C++) and `pnpm-lock.yaml` (TypeScript). This file describes the dependencies that
need more than "keep the copyright notice": how we comply and how to check it.

## LAME / libmp3lame (MP3 encoder) — LGPL-2.0-or-later

| | |
|---|---|
| Used for | MP3 export (ARCHITECTURE §4, ADR-021; encoder only, no decoder) |
| Licence | GNU Library General Public License v2 or later (`COPYING` in the tarball); LAME's usage notes in `LICENSE` |
| Version | 3.100 (official source release) |
| Source URL | https://downloads.sourceforge.net/project/lame/lame/3.100/lame-3.100.tar.gz |
| SHA-256 | `ddfe36cab873794038ae2c1210557ad34857a4b6bdc515785d1da9e175b1da1e` |
| Pinned in | `cmake/Dependencies.cmake` (`VIBE_LAME_VERSION`, `VIBE_LAME_URL`, `VIBE_LAME_SHA256`) |
| Build | `third_party/lame/CMakeLists.txt` + `third_party/lame/config.h` (target `vibe_mp3lame`, alias `vibe::mp3lame`) |

**How the SHA-256 was verified (T-092).** The tarball was downloaded from the URL above and hashed locally
(`sha256sum`: `ddfe36ca…b1da1e`, 1 524 133 bytes). The same SHA-256, SHA-1 `64c53b1a4d493237cef5e74944912cd9f98e618d`
and MD5 `83e260acbe4389b54fe08e0bdbf7cddb` are what SourceForge publishes for `lame/3.100/lame-3.100.tar.gz` on the
project's file listing (https://sourceforge.net/projects/lame/files/lame/3.100/). The configure step (CPM/FetchContent,
`URL_HASH SHA256=…`) refuses a download with a different hash; the tarball is never committed.

**What is built.** Only the encoder library: the C sources in `libmp3lame/` of the unmodified tarball. Not built:
the `lame` command-line frontend, the mpglib decoder (`HAVE_MPGLIB`, so `hip_*`/`lame_decode*` are absent), NASM/SSE
routines and the ACM/DirectShow wrappers. `config.h` replaces the header that LAME's `configure`/`Makefile.MSVC` would
generate and is the same for Linux (GCC/Clang), macOS (Clang, x86_64/arm64) and Windows (MSVC x64). Exports are the
public API listed in upstream's `include/libmp3lame.sym`, minus the functions this build does not compile (linker
version script on Linux, `-exported_symbols_list` on macOS, a `.def` file on Windows).

**LGPL compliance.**

1. *Separate, replaceable library.* libmp3lame is a shared library, never linked statically into Vibe DAW:
   `libmp3lame.so.0` (Linux, SONAME as upstream), `libmp3lame.0.dylib` (macOS, install name
   `@rpath/libmp3lame.0.dylib`), `libmp3lame.dll` (Windows, the DLL name upstream's MSVC build uses). The engine
   only uses LAME's public C API (`lame.h`), so a user can drop in their own (also modified) build of the same API
   in place of ours. This is the "suitable shared library mechanism" of LGPL-2.1 §6(b), whose terms we may use
   because LAME is licensed "version 2 or (at your option) any later version". Check: `ldd build/linux-debug/bin/vibe-engine`
   lists `libmp3lame.so.0`; on Windows `dumpbin /dependents vibe-engine.exe` lists `libmp3lame.dll`; on macOS
   `otool -L` lists `@rpath/libmp3lame.0.dylib`.
2. *Where the library sits.*
   - Build tree: `<build>/bin/` next to `vibe-engine` and `vibe-tests` (multi-config generators: `bin/<Config>/`).
     Linux executables find it via RPATH `$ORIGIN` (`CMAKE_BUILD_RPATH_USE_ORIGIN`), Windows via the exe folder,
     macOS via CMake's build RPATH.
   - Desktop app: next to `Vibe DAW.exe` (Windows) / `Vibe DAW` (Linux, RPATH `$ORIGIN`); in
     `Vibe DAW.app/Contents/Frameworks/` on macOS (RPATH `@executable_path/../Frameworks`).
3. *Licence text and source pointer travel with the binary.* Every build copies into `licenses/` next to the
   library (and next to the desktop app; macOS: `Contents/Resources/licenses/`):
   - `LAME-COPYING.txt` — the LGPL text (`COPYING` from the tarball),
   - `LAME-LICENSE.txt` — LAME's own usage notes (`LICENSE` from the tarball),
   - `LAME-SOURCE.txt` — version, source URL and SHA-256 of the exact tarball, that the sources are unmodified,
     and where the build scripts are (generated from `third_party/lame/LAME-SOURCE.txt.in`).
   The Windows CI artifact (`VibeDAW-windows-debug`) contains `libmp3lame.dll` and `licenses/LAME-*.txt`; the macOS
   artifact's zipped `.app` contains both inside the bundle. The Catch2 test `T-092 AC3 the LAME licence text and
   source pointer are in licenses/ next to the binaries` checks the build tree.
4. *No modifications.* We do not patch LAME. If we ever do, the patch must live in this repository (applied to a
   copy in the build tree, like the IXWebSocket patch), be listed here and in `LAME-SOURCE.txt`, and stay LGPL.
5. *Acknowledgement.* LAME's `LICENSE` asks for acknowledgement and a link to the LAME web site; `LAME-SOURCE.txt`
   names LAME and https://lame.sourceforge.io/. `vibe-engine --version` reports "LAME 3.100" (read from the loaded
   library).

**C runtime note (Windows).** The Debug build links the C runtime statically (`/MTd`), also into
`libmp3lame.dll`, so the DLL has its own heap. LAME frees everything it allocates (`lame_close`) and only writes
into caller buffers, so no memory crosses the boundary. Never pass a `FILE*` (or any CRT object) across it: do not
use `lame_mp3_tags_fid`; write the LAME tag with `lame_get_lametag_frame` into a buffer instead (as the tests do).

**Open point before a public release.** Today binaries are only distributed as CI artifacts for testing. LGPL
§4/§6 expect the corresponding source to be available from the distributor (or a written offer). Pointing to the
official SourceForge tarball with its SHA-256 is what we do now; whether to also publish the tarball next to each
release is a PM decision for the release process.

**Updating LAME.** Change `VIBE_LAME_VERSION`, `VIBE_LAME_URL` and `VIBE_LAME_SHA256` together, verify the hash
against the one SourceForge publishes, re-check the export list filter in `third_party/lame/CMakeLists.txt` (the
build fails on Windows/macOS if an exported function is missing) and update the table above.
