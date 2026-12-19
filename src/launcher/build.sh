#!/bin/bash
# Build "Behistun Launcher.app": the launcher (main.m), App Settings (settings.m) and Behistun Setup
# (setup.m), for Apple silicon Macs with macOS 11 and later. Needs the Command Line Tools; Xcode's
# actool, when present, compiles the Liquid Glass icon (Behistun.icon).
# usage: src/launcher/build.sh [OUTDIR]     (default: bin/)
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
OUT="${1:-$HERE/../../bin}"
APP="$OUT/Behistun Launcher.app"
TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT
rm -rf "$APP"
mkdir -p "$APP/Contents/MacOS" "$APP/Contents/Resources"
clang -fobjc-arc -O2 -arch arm64 -mmacosx-version-min=11.0 -framework Cocoa -Wall \
      -o "$APP/Contents/MacOS/Behistun Launcher" "$HERE/main.m" "$HERE/settings.m" "$HERE/setup.m" "$HERE/update.m"
# the icon: Behistun.icon (Icon Composer). With Xcode, actool compiles it (Assets.car, the Liquid Glass
# icon of macOS 26+, plus Behistun.icns for older systems); without, iconrender.m draws it into
# Behistun.icns (macOS 14+ reads the SVGs)
if xcrun --find actool >/dev/null 2>&1; then
  xcrun actool "$HERE/Behistun.icon" --compile "$APP/Contents/Resources" --platform macosx --minimum-deployment-target 11.0 \
        --app-icon Behistun --output-partial-info-plist "$TMP/partial.plist" >/dev/null
else
  clang -fobjc-arc -O2 -framework Cocoa -o "$TMP/iconrender" "$HERE/iconrender.m"
  "$TMP/iconrender" "$HERE/Behistun.icon" "$TMP/Behistun.iconset"
  iconutil -c icns -o "$APP/Contents/Resources/Behistun.icns" "$TMP/Behistun.iconset"
fi
cp "$HERE/Info.plist" "$APP/Contents/Info.plist"
cp "$HERE/settings.json" "$HERE/downloads.json" "$APP/Contents/Resources/"
printf 'APPL????' > "$APP/Contents/PkgInfo"
chmod -R go+rX "$APP"      # readable by everyone whatever the umask (installed in /Applications)
codesign -f -s - "$APP" 2>/dev/null || true
echo "built $APP"
# then record the sources it was built from: tools/binstamp.sh --update Behistun_Launcher.app
