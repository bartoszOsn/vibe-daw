#!/usr/bin/env bash
# Puts the desktop app for Windows into one folder, as users get it, and checks that nothing is missing.
#
# Usage: scripts/ci/stage_windows_app.sh <artefacts folder> <stage folder>     (from the repository root)
#
# The folder has "Vibe DAW.exe", libmp3lame.dll (LGPL, T-092), the UI (ui/), the MCP server (mcp-server/, T-100), the
# third-party notices (licenses/) and the GPLv3 LICENSE. The app links the C runtime and the WebView2 loader statically,
# so it needs no other DLL; the WebView2 Runtime ships with Windows 10/11. Debug symbols (.pdb) are left out.
set -euo pipefail

artefacts="$1"
stage="$2"

rm -rf "$stage"
mkdir -p "$stage"
cp "$artefacts/Vibe DAW.exe" "$artefacts/libmp3lame.dll" "$stage/"
cp -R "$artefacts/ui" "$artefacts/mcp-server" "$artefacts/licenses" "$stage/"
cp LICENSE "$stage/LICENSE.txt"
find "$stage" -type f | sort

# T-092: LAME; T-117 AC2: ASIO SDK; T-132: Rubber Band (docs/THIRD_PARTY.md).
for file in ui/index.html mcp-server/dist/main.js mcp-server/dist/THIRD_PARTY_LICENSES.txt \
            licenses/LAME-COPYING.txt licenses/LAME-LICENSE.txt licenses/LAME-SOURCE.txt \
            licenses/ASIO-SDK-LICENSE.txt licenses/ASIO-SDK-GPL-3.0.txt licenses/ASIO-SDK-SOURCE.txt \
            licenses/RUBBERBAND-GPL-3.0.txt licenses/RUBBERBAND-SOURCE.txt; do
  [ -s "$stage/$file" ] || { echo "::error::missing $file in the app folder"; exit 1; }
done
cmp "$stage/licenses/ASIO-SDK-LICENSE.txt" third_party/asiosdk/LICENSE.txt

# T-100 AC3: the MCP server is at the path app.getMcpInfo looks for and runs with plain node outside the repository.
sandbox="$(mktemp -d)"
cp "$stage/mcp-server/dist/main.js" "$sandbox/main.js"
(cd "$sandbox" && node main.js --help)
rm -rf "$sandbox"
