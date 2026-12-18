#!/usr/bin/env bash
# One-time setup per clone: git hooks, executable bits, develop branch, and (on Debian/Ubuntu Linux)
# the system packages needed to build the engine (JUCE + Tracktion Engine).
# Safe to re-run. Set VIBE_SKIP_DEPS=1 to skip the package installation.
set -euo pipefail
root="$(git rev-parse --show-toplevel)"
cd "$root"
git config core.hooksPath scripts/githooks
chmod +x scripts/*.sh scripts/githooks/* scripts/hooks/*.py scripts/backlog.py
if git show-ref --verify --quiet refs/remotes/origin/develop && ! git show-ref --verify --quiet refs/heads/develop; then
  git branch --track develop origin/develop
fi

# Linux build dependencies. Windows and macOS need no system packages here
# (Visual Studio / Xcode command line tools + CMake + Ninja are expected).
install_linux_build_deps() {
  if [[ "${VIBE_SKIP_DEPS:-0}" == "1" ]]; then
    echo "VIBE_SKIP_DEPS=1: skipping build dependency installation."
    return 0
  fi
  if ! command -v apt-get >/dev/null 2>&1 || ! command -v dpkg-query >/dev/null 2>&1; then
    echo "Not a Debian/Ubuntu system: install the JUCE Linux dependencies manually (see scripts/setup.sh)."
    return 0
  fi
  local packages=(
    # Toolchain
    build-essential cmake ninja-build pkg-config ccache git clang-format
    # JUCE core/audio
    libasound2-dev
    # JUCE graphics/gui (required by tracktion_engine -> juce_gui_extra)
    libfreetype-dev libfontconfig1-dev
    libx11-dev libxcomposite-dev libxcursor-dev libxext-dev libxinerama-dev libxrandr-dev libxrender-dev
  )
  local missing=()
  local p
  for p in "${packages[@]}"; do
    if ! dpkg-query -W -f='${Status}' "$p" 2>/dev/null | grep -q "install ok installed"; then
      missing+=("$p")
    fi
  done
  if [[ ${#missing[@]} -eq 0 ]]; then
    echo "Linux build dependencies already installed."
    return 0
  fi
  echo "Installing Linux build dependencies: ${missing[*]}"
  local sudo=()
  if [[ "$(id -u)" -ne 0 ]]; then
    sudo=(sudo)
  fi
  if ! "${sudo[@]}" env DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends "${missing[@]}"; then
    "${sudo[@]}" apt-get update
    "${sudo[@]}" env DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends "${missing[@]}"
  fi
}

if [[ "$(uname -s)" == "Linux" ]]; then
  install_linux_build_deps
fi

# Minimum tool versions: CMakePresets.json v6 needs CMake >= 3.25; .clang-format uses
# InsertNewlineAtEOF, which needs clang-format >= 16. Ubuntu 24.04 or newer provides both via apt.
version_ge() { [[ "$(printf '%s\n%s\n' "$2" "$1" | sort -V | head -n1)" == "$2" ]]; }
check_tool_version() {
  local tool="$1" min="$2" version
  if ! command -v "$tool" >/dev/null 2>&1; then
    echo "WARNING: $tool not found (need >= $min to build / format)." >&2
    return 0
  fi
  version="$("$tool" --version | grep -oE '[0-9]+\.[0-9]+(\.[0-9]+)?' | head -n1)"
  if ! version_ge "$version" "$min"; then
    echo "ERROR: $tool $version is too old (need >= $min). Use Ubuntu 24.04+ or install a newer $tool." >&2
    return 1
  fi
}
tools_ok=1
check_tool_version cmake 3.25 || tools_ok=0
check_tool_version clang-format 16 || tools_ok=0
if [[ "$tools_ok" -ne 1 ]]; then
  echo "Setup incomplete: fix the tool versions above." >&2
  exit 1
fi

echo "Setup done. Git hooks: scripts/githooks. Start work on branch 'develop'."
echo "Build: cmake --preset linux-debug && cmake --build --preset linux-debug"
echo "Tip: export CPM_SOURCE_CACHE=\$HOME/.cache/CPM to share dependency downloads between worktrees."
