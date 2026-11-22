#!/usr/bin/env bash
#-------------------------------------------------------------------------------
# Builds "MPC Virtual Display.app" against a Remote Screen SDK release.
#
#   ./build.sh [path to an unzipped SDK, or an SDK .zip]
#
# Default SDK: the newest zip in ../../builds/remote-screen-sdk-release/dist/
# (beside this repository's checkout).
# Output: macos/build/MPC Virtual Display.app (universal, macOS 13+).
#
# Environment:
#   CODESIGN_IDENTITY  Sign with this identity: a name or SHA-1 from
#                      "security find-identity -v -p codesigning", or "-" for
#                      ad-hoc. Default: the first in your keychain of
#                      "Developer ID Application: inMusic LLC", then any
#                      "Apple Development" identity, else ad-hoc.
#
# Why it matters: macOS ties the Screen Recording and Accessibility permissions
# to the app's signature. With a real identity they survive rebuilds. An
# ad-hoc signature changes with every build, so macOS treats each build as a
# new app and asks again, even though System Settings shows the old grant
# switched on.
#-------------------------------------------------------------------------------

set -Eeuo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
BUILD="$HERE/build"
APP="$BUILD/MPC Virtual Display.app"
SDK="${1:-}"

fail() { echo "ERROR: $*" >&2; exit 1; }

if [[ -z "$SDK" ]]; then
    SDK="$(ls -t "$HERE"/../../builds/remote-screen-sdk-release/dist/inmusic-remote-screen-sdk-*.zip 2>/dev/null | head -1 || true)"
    [[ -n "$SDK" ]] || fail "No SDK given and none found in ../../builds/remote-screen-sdk-release/dist"
fi

if [[ "$SDK" == *.zip ]]; then
    rm -rf "$BUILD/sdk"
    mkdir -p "$BUILD/sdk"
    ditto -x -k "$SDK" "$BUILD/sdk"
    SDK="$(find "$BUILD/sdk" -maxdepth 1 -mindepth 1 -type d | head -1)"
fi

[[ -f "$SDK/include/inmusic/remote_screen.h" ]] || fail "$SDK is not a Remote Screen SDK"
[[ -f "$SDK/lib/macos/libinmusic_remote_screen.2.dylib" ]] || fail "$SDK has no macOS library"
echo "Using SDK: $SDK"

rm -rf "$APP"
mkdir -p "$APP/Contents/MacOS" "$APP/Contents/Frameworks" "$APP/Contents/Resources"
cp "$HERE/resources/Info.plist" "$APP/Contents/"
cp "$HERE/resources/AppIcon.icns" "$APP/Contents/Resources/"  # Same icon as the Remote Screen Viewer app

clang -fobjc-arc -fmodules -O2 -Wall -Wextra -Wno-unused-parameter \
      -arch arm64 -arch x86_64 -mmacosx-version-min=13.0 \
      -I "$SDK/include" \
      "$HERE"/src/*.m \
      -L "$SDK/lib/macos" -linmusic_remote_screen \
      -framework AppKit -framework ScreenCaptureKit -framework CoreMedia \
      -framework CoreVideo -framework CoreGraphics -framework ApplicationServices \
      -Wl,-rpath,@executable_path/../Frameworks \
      -o "$APP/Contents/MacOS/MPC Virtual Display"

cp "$SDK/lib/macos/libinmusic_remote_screen.2.dylib" "$SDK/lib/macos/libusb-1.0.dylib" \
   "$APP/Contents/Frameworks/"

# The SHA-1 of the first code-signing identity whose name contains $1.
find_identity() {
    security find-identity -v -p codesigning 2>/dev/null |
        awk -v want="$1" 'index($0, "\"" want) { print $2; exit }'
}

IDENTITY="${CODESIGN_IDENTITY:-}"
if [[ -z "$IDENTITY" ]]; then
    IDENTITY="$(find_identity "Developer ID Application: inMusic LLC")"
    [[ -n "$IDENTITY" ]] || IDENTITY="$(find_identity "Apple Development:")"
    if [[ -z "$IDENTITY" ]]; then
        IDENTITY="-"
        echo "WARNING: no code-signing identity found, so the app is ad-hoc signed. macOS will ask for" >&2
        echo "         Screen Recording and Accessibility again after every rebuild." >&2
    fi
fi
echo "Signing with: $IDENTITY"
codesign --force --sign "$IDENTITY" "$APP/Contents/Frameworks/"*.dylib
if [[ "$IDENTITY" == "-" ]]; then
    codesign --force --sign - "$APP"
else
    # Hardened runtime, for notarisation. The SDK dylibs are re-signed with the
    # same identity above, so library validation accepts them.
    TIMESTAMP=(--timestamp=none)
    if security find-identity -v -p codesigning | grep "$IDENTITY" | grep -q "Developer ID"; then
        TIMESTAMP=(--timestamp) # Needed for notarisation, and needs the network
    fi
    codesign --force --sign "$IDENTITY" --options runtime "${TIMESTAMP[@]}" "$APP"
fi

echo "Built: $APP"
