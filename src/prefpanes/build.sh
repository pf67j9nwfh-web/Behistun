#!/bin/bash
# Build the PowerPC pane host on Snow Leopard; its icon on macOS 14 or later. (The list of panes is in
# Behistun Launcher: src/launcher, RLPanes.)
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
OUT="$HERE/../../bin"
# the BehistunSettings icon (Icon Composer document) as AppIcon.icns in a bundle: macOS 14 or later
# (src/launcher/iconrender.m draws the SVG layers)
# (with Xcode: actool's Assets.car + BehistunSettings.icns; without: iconrender.m's .icns)
settings_icon() {
  local T; T="$(mktemp -d)"
  mkdir -p "$1/Contents/Resources"; rm -f "$1/Contents/Resources/AppIcon.icns"
  if xcrun --find actool >/dev/null 2>&1; then
    xcrun actool "$HERE/BehistunSettings.icon" --compile "$1/Contents/Resources" --platform macosx --minimum-deployment-target 10.13 \
          --app-icon BehistunSettings --output-partial-info-plist "$T/partial.plist" >/dev/null
  else
    clang -fobjc-arc -O2 -framework Cocoa -o "$T/iconrender" "$HERE/../launcher/iconrender.m" &&
      "$T/iconrender" "$HERE/BehistunSettings.icon" "$T/BehistunSettings.iconset" &&
      iconutil -c icns -o "$1/Contents/Resources/BehistunSettings.icns" "$T/BehistunSettings.iconset"
  fi
  /usr/libexec/PlistBuddy -c "Set :CFBundleIconFile BehistunSettings" "$1/Contents/Info.plist"
  /usr/libexec/PlistBuddy -c "Delete :CFBundleIconName" "$1/Contents/Info.plist" 2>/dev/null || true
  /usr/libexec/PlistBuddy -c "Add :CFBundleIconName string BehistunSettings" "$1/Contents/Info.plist"
  rm -rf "$T"
}
case "${1:-}" in
  icons)   # the host is built on Snow Leopard, which cannot draw the icon
    settings_icon "$OUT/prefpanes/Behistun Preference Pane Host.app"
    ;;
  host)
    H="$OUT/prefpanes/Behistun Preference Pane Host.app"
    mkdir -p "$H/Contents/MacOS"
    gcc -arch ppc -mmacosx-version-min=10.4 -O2 -Wall -framework Cocoa -framework PreferencePanes "$HERE/main.m" -o "$H/Contents/MacOS/Behistun Preference Pane Host"
    cat > "$H/Contents/Info.plist" <<'PLIST'
<?xml version="1.0" encoding="UTF-8"?>
<plist version="1.0"><dict>
<key>CFBundleExecutable</key><string>Behistun Preference Pane Host</string>
<key>CFBundleIdentifier</key><string>io.github.behistun.prefpanehost</string>
<key>CFBundleName</key><string>Preference Pane</string>
<key>CFBundlePackageType</key><string>APPL</string>
<key>CFBundleIconFile</key><string>AppIcon</string>
</dict></plist>
PLIST
    ;;
  *) echo "usage: $0 host|icons" >&2; exit 2;;
esac
# then record the sources it was built from: tools/binstamp.sh --update prefpanes
