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

echo "==> Building release SwiftUI app"
swift build -c release --product DiskhopperApp
BIN_PATH="$(swift build -c release --show-bin-path | tail -1)/DiskhopperApp"
if [[ ! -x "$BIN_PATH" ]]; then
  echo "error: release binary not found at $BIN_PATH" >&2
  exit 1
fi

echo "==> Assembling $APP_DIR"
rm -rf "$BUILD_DIR/app-bundle"
mkdir -p "$APP_DIR/Contents/MacOS" "$APP_DIR/Contents/Resources"
cp "$BIN_PATH" "$APP_DIR/Contents/MacOS/Diskhopper"
cp "$ROOT/macos/AppBundle/Info.plist" "$APP_DIR/Contents/Info.plist"
cp "$ROOT/macos/AppBundle/AppIcon.icns" "$APP_DIR/Contents/Resources/AppIcon.icns"
cp "$ROOT/macos/Sources/DiskhopperApp/Resources/logo.png" "$APP_DIR/Contents/Resources/logo.png"

# Include SwiftPM resource bundle if present (supports Bundle.module lookups).
RES_BUNDLE="$(dirname "$BIN_PATH")/Diskhopper_DiskhopperApp.bundle"
if [[ -d "$RES_BUNDLE" ]]; then
  cp -R "$RES_BUNDLE" "$APP_DIR/Contents/Resources/"
fi

plutil -lint "$APP_DIR/Contents/Info.plist"

echo "==> Ad-hoc code signing (local distribution)"
codesign --force --deep --sign - --timestamp=none "$APP_DIR"
codesign --verify --deep --strict "$APP_DIR"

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
