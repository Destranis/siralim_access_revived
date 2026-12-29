#!/usr/bin/env bash
# Installs the macOS accessibility mod into the installed Steam game (in place).
#
# The game bundle is not duplicated: the installer copies it to a staging folder, adds the mod and
# Prism, makes the arm64 game binary load the mod (an LC_LOAD_DYLIB entry), re-signs the staged
# copy, then swaps it into the Steam folder. Steam launches the game with the mod; no launcher or
# environment variables are needed.
# To restore the original game, use Steam: right-click Siralim Ultimate > Properties >
# Installed Files > Verify integrity of game files.
#
#   ./install-mac.sh             build (if needed) and install
#   ./install-mac.sh --uninstall remove the mod and restore the original launcher binary
set -euo pipefail
cd "$(dirname "$0")"
ROOT=$(cd .. && pwd)
GAME_APP="${GAME_APP:-$HOME/Library/Application Support/Steam/steamapps/common/Siralim Ultimate/SiralimUltimate.app}"
GAME_DIR="$(dirname "$GAME_APP")"

if [ ! -d "$GAME_APP" ]; then
    echo "Siralim Ultimate not found at: $GAME_APP" >&2
    echo "Set GAME_APP to the SiralimUltimate.app path." >&2
    exit 1
fi
MACOS="$GAME_APP/Contents/MacOS"

if [ "${1:-}" = "--uninstall" ]; then
    # Work on a staged copy for the same reason as the install (macOS protects app bundles).
    STAGE=$(mktemp -d "$HOME/Library/Caches/SiralimAccessInstall.XXXXXX")
    trap 'rm -rf "$STAGE"' EXIT
    ditto "$GAME_APP" "$STAGE/SiralimUltimate.app"
    S="$STAGE/SiralimUltimate.app/Contents/MacOS"
    rm -f "$S/libsiralimaccess.dylib" "$S/libprism.dylib"
    codesign --force --deep --sign - "$STAGE/SiralimUltimate.app" >/dev/null
    mv "$GAME_APP" "$GAME_DIR/.SiralimUltimate.old.$$"
    if ! mv "$STAGE/SiralimUltimate.app" "$GAME_APP"; then
        mv "$GAME_DIR/.SiralimUltimate.old.$$" "$GAME_APP"
        echo "Could not replace the game bundle." >&2
        exit 1
    fi
    rm -rf "$GAME_DIR/.SiralimUltimate.old.$$"
    echo "Mod removed. For a pristine game, also run Steam 'Verify integrity of game files'."
    exit 0
fi

"$ROOT/src/build-mac.sh"

STAGE=$(mktemp -d "$HOME/Library/Caches/SiralimAccessInstall.XXXXXX")
trap 'rm -rf "$STAGE"' EXIT
echo "Staging a copy of the game..."
ditto "$GAME_APP" "$STAGE/SiralimUltimate.app"
S="$STAGE/SiralimUltimate.app/Contents/MacOS"

cp "$ROOT/build-mac/libprism.dylib" "$S/libprism.dylib"
cp "$ROOT/build-mac/libsiralimaccess.dylib" "$S/libsiralimaccess.dylib"
# Make the arm64 game binary load the mod by itself (Steam starts the binary directly).
python3 "$ROOT/src/mac/add_load_dylib.py" "$S/SiralimUltimate" "@executable_path/libsiralimaccess.dylib" arm64

echo "Signing the staged game..."
codesign --force --deep --sign - --entitlements "$ROOT/src/mac/entitlements.plist" "$STAGE/SiralimUltimate.app"

echo "Installing into the Steam game folder..."
mv "$GAME_APP" "$GAME_DIR/.SiralimUltimate.old.$$"
if ! mv "$STAGE/SiralimUltimate.app" "$GAME_APP"; then
    mv "$GAME_DIR/.SiralimUltimate.old.$$" "$GAME_APP"
    echo "Could not replace the game bundle. Nothing was changed." >&2
    exit 1
fi
rm -rf "$GAME_DIR/.SiralimUltimate.old.$$"

echo
echo "Installed into: $GAME_APP"
echo "Start the game from Steam. Start VoiceOver first for screen-reader speech; press F3 to switch"
echo "between VoiceOver and AVSpeech, F4 for the next voice, F6 for rate (Shift+F4 / Shift+F6 backwards)."
echo "To restore the original game: Steam > Siralim Ultimate > Properties > Installed Files >"
echo "Verify integrity of game files."
