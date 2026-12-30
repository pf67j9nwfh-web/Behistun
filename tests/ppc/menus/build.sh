#!/bin/bash
# build.sh OUT: the menu test apps, with Xcode 3 in a subsystem: GCC="/Library/Behistun/behistun-dev gcc-4.0" ARCHS="-arch ppc" (or ppc64: Cocoa only)
HERE="$(cd "$(dirname "$0")" && pwd)"; OUT=${1:-$HERE/build}; ARCHS=${ARCHS:--arch ppc}
mk() { local A="$OUT/$1.app"; mkdir -p "$A/Contents/MacOS"; shift 0
  ${GCC:-gcc-4.0} $ARCHS -w -O1 -isysroot /Developer/SDKs/MacOSX10.5.sdk -mmacosx-version-min=10.5 "${@:3}" -o "$A/Contents/MacOS/$1" "$HERE/$2" || return 1
  printf '<?xml version="1.0" encoding="UTF-8"?>\n<plist version="1.0"><dict><key>CFBundleExecutable</key><string>%s</string><key>CFBundleIdentifier</key><string>io.github.behistun.test.%s</string><key>CFBundleName</key><string>%s</string><key>CFBundlePackageType</key><string>APPL</string><key>NSPrincipalClass</key><string>NSApplication</string></dict></plist>\n' "$1" "$1" "$1" > "$A/Contents/Info.plist"; }
case "$ARCHS" in *ppc64*) ;; *) mk MenuEvents carbon.c -framework Carbon; mk MenuWNE carbon.c -framework Carbon -DMODE_WNE;; esac
mk MenuCocoa cocoa.m -framework Cocoa
