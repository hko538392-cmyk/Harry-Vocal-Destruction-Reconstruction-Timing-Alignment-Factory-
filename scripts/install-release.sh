#!/usr/bin/env bash
# Installs the HVDA plugins that sit next to this script (from a release zip) into your user plugin folders.
#   Audio Units (*.component) -> ~/Library/Audio/Plug-Ins/Components
#   VST3 plugins (*.vst3)     -> ~/Library/Audio/Plug-Ins/VST3
# It only copies, and it clears macOS's download-quarantine flag on the copies. An older copy of the same plugin is
# moved (not deleted) to ~/Library/Audio/Plug-Ins/HVDA-previous/. It uses no network and needs no admin rights.
# Read it before you run it: bash install.sh
set -euo pipefail

if [[ "$(id -u)" == "0" ]]; then
  echo "Do not run this with sudo: it installs into your own user folders." >&2
  exit 1
fi

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
BASE="$HOME/Library/Audio/Plug-Ins"
STAMP="$(date +%Y%m%d-%H%M%S)"
installed=0

install_one() { # source-bundle destination-folder
  local src="$1" destdir="$2" name dest
  name="$(basename "$src")"
  dest="$destdir/$name"
  mkdir -p "$destdir"
  if [[ -e "$dest" ]]; then
    mkdir -p "$BASE/HVDA-previous/$STAMP"
    mv "$dest" "$BASE/HVDA-previous/$STAMP/$name"
    echo "  moved the old copy to ~/Library/Audio/Plug-Ins/HVDA-previous/$STAMP/"
  fi
  ditto "$src" "$dest"
  xattr -dr com.apple.quarantine "$dest" 2>/dev/null || true
  echo "installed: $dest"
  installed=$((installed + 1))
}

shopt -s nullglob
for p in "$HERE"/*.component; do install_one "$p" "$BASE/Components"; done
for p in "$HERE"/*.vst3; do install_one "$p" "$BASE/VST3"; done

if [[ "$installed" == "0" ]]; then
  echo "No .component or .vst3 files found next to this script." >&2
  exit 1
fi
echo
echo "Done. Quit and reopen your DAW so it rescans plugins."
