#!/usr/bin/env bash
set -euo pipefail

# Notarize a Developer-ID-signed Diskhopper.app and/or DMG.
# Requires: Xcode CLT, Apple Developer Program membership, and credentials.
#
# Usage:
#   APP_IDENTITY="Developer ID Application: Your Name (TEAMID)" \
#   NOTARY_PROFILE="diskhopper-notary" \
#   bash scripts/notarize_macos_app.sh
#
# One-time credential setup (stores an app-specific-password profile in Keychain):
#   xcrun notarytool store-credentials "diskhopper-notary" \
#     --apple-id "you@example.com" --team-id TEAMID --password "app-specific-password"

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="$ROOT/build"
APP_DIR="$BUILD_DIR/app-bundle/Diskhopper.app"
DMG_OUT_DEFAULT="$ROOT/Diskhopper-0.6.0-macOS-arm64.dmg"

: "${APP_IDENTITY:?Set APP_IDENTITY to your Developer ID Application identity}"
: "${NOTARY_PROFILE:?Set NOTARY_PROFILE to a notarytool keychain profile name}"
DMG_OUT="${DMG_OUT:-$DMG_OUT_DEFAULT}"

if [[ ! -d "$APP_DIR" ]]; then
  echo "error: $APP_DIR not found. Run scripts/build_macos_app.sh first." >&2
  exit 1
fi

echo "==> Signing with Developer ID: $APP_IDENTITY"
codesign --force --deep --options runtime --timestamp --sign "$APP_IDENTITY" \
  "$APP_DIR/Contents/Helpers/diskhopper"
codesign --force --deep --options runtime --timestamp --sign "$APP_IDENTITY" \
  "$APP_DIR"
codesign --verify --deep --strict "$APP_DIR"
spctl -a -vvv --type exec "$APP_DIR" || true

echo "==> Submitting app zip for notarization"
ZIP_OUT="$BUILD_DIR/Diskhopper-notarize.zip"
rm -f "$ZIP_OUT"
ditto -c -k --keepParent "$APP_DIR" "$ZIP_OUT"
xcrun notarytool submit "$ZIP_OUT" --keychain-profile "$NOTARY_PROFILE" --wait
xcrun stapler staple "$APP_DIR"

if [[ -f "$DMG_OUT" ]]; then
  echo "==> Signing and notarizing DMG $DMG_OUT"
  codesign --force --timestamp --sign "$APP_IDENTITY" "$DMG_OUT"
  xcrun notarytool submit "$DMG_OUT" --keychain-profile "$NOTARY_PROFILE" --wait
  xcrun stapler staple "$DMG_OUT"
fi

echo "Done. Signed + notarized:"
echo "  App: $APP_DIR"
[[ -f "$DMG_OUT" ]] && echo "  DMG: $DMG_OUT"
