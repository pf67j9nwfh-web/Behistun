#!/bin/bash
# Build bin/savers/BehistunSaverShim.saver (the native screen saver that runs a PowerPC one; macOS's screen saver
# host loads it) and bin/savers/behistun-saveragent (the launch agent that starts the PowerPC saver's host):
# arm64, like ppcx.
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
OUT="$HERE/../../bin/savers"
S="$OUT/BehistunSaverShim.saver"
mkdir -p "$OUT"; rm -rf "$S"; mkdir -p "$S/Contents/MacOS" "$S/Contents/Resources"
clang -fobjc-arc -O2 -arch arm64 -mmacosx-version-min=11.0 -bundle -framework Cocoa -framework ScreenSaver -framework QuartzCore \
      -o "$S/Contents/MacOS/BehistunSaverShim" "$HERE/shim/BehistunSaverShim.m"
cat > "$S/Contents/Info.plist" <<'EOF'
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
	<key>CFBundleExecutable</key><string>BehistunSaverShim</string>
	<key>CFBundleIdentifier</key><string>io.github.behistun.savershim.000000000000</string>
	<key>CFBundleName</key><string>Behistun Saver</string>
	<key>CFBundlePackageType</key><string>BNDL</string>
	<key>CFBundleShortVersionString</key><string>1.0</string>
	<key>NSPrincipalClass</key><string>BehistunSaverShim_000000000000</string>
</dict></plist>
EOF
nm "$S/Contents/MacOS/BehistunSaverShim" | grep -c BehistunSaverShim_000000000000 | sed 's/^/placeholder symbols: /'
chmod -R go+rX "$S"   # (a umask of 077 left it unreadable to the copying user once installed)
echo "built $S"
# the agent that starts a saver's host (launch agent com.behistun.ppc.saverhelper)
A="$OUT/behistun-saveragent"
clang -fobjc-arc -O2 -arch arm64 -mmacosx-version-min=11.0 -framework Foundation -o "$A" "$HERE/agent/saveragent.m"
echo "built $A"
