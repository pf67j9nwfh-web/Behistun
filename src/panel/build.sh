#!/bin/bash
# Build bin/Behistun Panel.app (arm64) with BehistunPanel.icon.
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
REPO="$(cd "$HERE/../.." && pwd)"
APP="$REPO/bin/Behistun Panel.app"
rm -rf "$APP"
mkdir -p "$APP/Contents/MacOS" "$APP/Contents/Resources"
cp "$HERE/Info.plist" "$APP/Contents/Info.plist"
cp "$HERE/widgethost.py" "$APP/Contents/Resources/widgethost.py"
chmod 755 "$APP/Contents/Resources/widgethost.py"
cp -R "$HERE/restorer" "$APP/Contents/Resources/Restorer"
# Reuse BehistunSettings icon (compiled Assets.car + icns)
ICON="$HERE/BehistunPanel.icon"
if [ -d "$ICON" ] && xcrun --find actool >/dev/null 2>&1; then
  T="$(mktemp -d)"
  xcrun actool "$ICON" --compile "$APP/Contents/Resources" --platform macosx --minimum-deployment-target 11.0 \
    --app-icon BehistunPanel --output-partial-info-plist "$T/partial.plist" >/dev/null
  rm -rf "$T"
elif [ -f "$REPO/bin/prefpanes/Behistun Preference Pane Host.app/Contents/Resources/BehistunSettings.icns" ]; then
  cp "$REPO/bin/prefpanes/Behistun Preference Pane Host.app/Contents/Resources/BehistunSettings.icns" "$APP/Contents/Resources/"
  cp "$REPO/bin/prefpanes/Behistun Preference Pane Host.app/Contents/Resources/Assets.car" "$APP/Contents/Resources/" 2>/dev/null || true
fi
clang -arch arm64 -mmacosx-version-min=11.0 -fobjc-arc -O2 -Wall -Wextra -Wno-unused-parameter \
  -framework Cocoa -framework WebKit -framework QuartzCore \
  "$HERE/main.m" -o "$APP/Contents/MacOS/Behistun Panel"
codesign --force --sign - "$APP" >/dev/null 2>&1 || true
echo "built $APP"
