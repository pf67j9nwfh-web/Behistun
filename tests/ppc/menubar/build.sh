#!/bin/bash
# build.sh: the five PowerPC menu bar test apps into ./build (Snow Leopard, Xcode 3.2 PowerPC compilers)
# with Xcode 3 in the 64-bit subsystem: GCC="/Library/Behistun/behistun-dev gcc-4.0" ARCHS="-arch ppc64" OUT=/tmp/menubar
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
OUT="${OUT:-$HERE/build}"; mkdir -p "$OUT"
mk() {   # mk DEFINE "App Name" bundle-id uielement(0/1)
  local APP="$OUT/$2.app"
  rm -rf "$APP"; mkdir -p "$APP/Contents/MacOS" "$APP/Contents/Resources"
  ${GCC:-gcc-4.0} ${ARCHS:--arch ppc} -O1 -isysroot /Developer/SDKs/MacOSX10.5.sdk -mmacosx-version-min=${MIN:-10.4} -D$1 \
    -framework Cocoa -framework Carbon -o "$APP/Contents/MacOS/$2" "$HERE/main.m"
  local UI=""; [ "$4" = 1 ] && UI="<key>LSUIElement</key><string>1</string>"
  cat > "$APP/Contents/Info.plist" <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
	<key>CFBundleExecutable</key><string>$2</string>
	<key>CFBundleIdentifier</key><string>$3</string>
	<key>CFBundleName</key><string>$2</string>
	<key>CFBundlePackageType</key><string>APPL</string>
	<key>CFBundleShortVersionString</key><string>1.0</string>
	<key>CFBundleVersion</key><string>1</string>
	<key>LSMinimumSystemVersion</key><string>10.4</string>
	<key>NSPrincipalClass</key><string>NSApplication</string>
	$UI
</dict>
</plist>
EOF
  printf 'APPL????' > "$APP/Contents/PkgInfo"
  file "$APP/Contents/MacOS/$2"
}
mk MODE_DOCK "PPC Menu Dock" io.github.behistun.test.menudock 0
mk MODE_BAR "PPC Menu Bar Only" io.github.behistun.test.menubar 1
mk MODE_DYN "PPC Menu Dynamic" io.github.behistun.test.menudyn 1
mk MODE_ICON "PPC Menu Icon" io.github.behistun.test.menuicon 1
mk MODE_MORE "PPC Menu More" io.github.behistun.test.menumore 1
echo built
