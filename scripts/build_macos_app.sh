#!/usr/bin/env bash
# Builds Diskhopper.app (with icon + resources) and a drag-and-drop DMG.
# Usage: bash scripts/build_macos_app.sh
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"

APP_VERSION="0.6.0"
ARCH="$(uname -m)"
BUILD_DIR="$ROOT/build"
APP_DIR="$BUILD_DIR/app-bundle/Diskhopper.app"
DMG_STAGE="$BUILD_DIR/dmg-staging"
DMG_OUT="$ROOT/Diskhopper-${APP_VERSION}-macOS-${ARCH}.dmg"

echo "==> Rendering icon and logo assets"
swift scripts/render_icon.swift

echo "==> Building C++ CLI (diskhopper)"
JOBS="$(sysctl -n hw.ncpu 2>/dev/null || echo 4)"
cmake -S "$ROOT" -B "$BUILD_DIR" -DCMAKE_BUILD_TYPE=Release >/dev/null
cmake --build "$BUILD_DIR" --target diskhopper -j "$JOBS" >/dev/null
CLI_BIN="$BUILD_DIR/cli/diskhopper"
if [[ ! -x "$CLI_BIN" ]]; then
  echo "error: C++ CLI binary not found at $CLI_BIN" >&2
  exit 1
fi

echo "==> Building release SwiftUI app"
swift build -c release --product DiskhopperApp
BIN_PATH="$(swift build -c release --show-bin-path | tail -1)/DiskhopperApp"
if [[ ! -x "$BIN_PATH" ]]; then
  echo "error: release binary not found at $BIN_PATH" >&2
  exit 1
fi

echo "==> Assembling $APP_DIR"
rm -rf "$BUILD_DIR/app-bundle"
mkdir -p "$APP_DIR/Contents/MacOS" "$APP_DIR/Contents/Helpers" "$APP_DIR/Contents/Resources"
cp "$BIN_PATH" "$APP_DIR/Contents/MacOS/Diskhopper"
# Note: CLI goes in Contents/Helpers (not Contents/MacOS/diskhopper) because APFS is
# case-insensitive by default and 'diskhopper' would collide with 'Diskhopper'.
cp "$CLI_BIN" "$APP_DIR/Contents/Helpers/diskhopper"
chmod 755 "$APP_DIR/Contents/Helpers/diskhopper"
cp "$ROOT/macos/AppBundle/Info.plist" "$APP_DIR/Contents/Info.plist"
cp "$ROOT/macos/AppBundle/AppIcon.icns" "$APP_DIR/Contents/Resources/AppIcon.icns"
cp "$ROOT/macos/Sources/DiskhopperApp/Resources/logo.png" "$APP_DIR/Contents/Resources/logo.png"

# Include SwiftPM resource bundle if present (supports Bundle.module lookups).
RES_BUNDLE="$(dirname "$BIN_PATH")/Diskhopper_DiskhopperApp.bundle"
if [[ -d "$RES_BUNDLE" ]]; then
  cp -R "$RES_BUNDLE" "$APP_DIR/Contents/Resources/"
fi

plutil -lint "$APP_DIR/Contents/Info.plist"

echo "==> Ad-hoc code signing (local distribution, inner binaries first)"
codesign --force --sign - --timestamp=none "$APP_DIR/Contents/Helpers/diskhopper"
codesign --force --sign - --timestamp=none "$APP_DIR"
codesign --verify --deep --strict "$APP_DIR"

echo "==> Smoke-testing bundled CLI"
"$APP_DIR/Contents/Helpers/diskhopper" --version
"$APP_DIR/Contents/Helpers/diskhopper" schedule status --json >/dev/null

echo "==> Building DMG $DMG_OUT"
rm -rf "$DMG_STAGE"
mkdir -p "$DMG_STAGE"
cp -R "$APP_DIR" "$DMG_STAGE/Diskhopper.app"
ln -s /Applications "$DMG_STAGE/Applications"
cp "$ROOT/macos/AppBundle/AppIcon.icns" "$DMG_STAGE/.VolumeIcon.icns"
hdiutil create -volname "Diskhopper" -srcfolder "$DMG_STAGE" -ov -format UDZO "$DMG_OUT" >/dev/null
rm -rf "$DMG_STAGE"

echo "Done:"
echo "  App: $APP_DIR"
echo "  DMG: $DMG_OUT"
echo ""
echo "Note: this build is ad-hoc signed for local use (not notarized)."
echo "For a notarized release, see scripts/notarize_macos_app.sh."
