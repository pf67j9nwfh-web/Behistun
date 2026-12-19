#!/bin/bash
# Build "Behistun Media.app", the Photos and Music bridge for PowerPC apps' media browsers (ppcx's media.c starts it):
# arm64, like ppcx. usage: src/mediabridge/build.sh [OUT]   (default: bin/Behistun Media.app); installed in native/
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
OUT="${1:-$HERE/../../bin/Behistun Media.app}"
rm -rf "$OUT"
mkdir -p "$OUT/Contents/MacOS"
cp "$HERE/Info.plist" "$OUT/Contents/Info.plist"
clang -O2 -fobjc-arc -arch arm64 -mmacosx-version-min=11.0 -Wall -Wno-deprecated-declarations -o "$OUT/Contents/MacOS/Behistun Media" "$HERE/main.m" \
  -framework Foundation -framework AppKit -framework Photos -framework AVFoundation -framework ImageIO -framework CoreGraphics -framework iTunesLibrary
codesign -s - -f "$OUT"
echo "built $OUT"
# then record the sources it was built from: tools/binstamp.sh --update Behistun_Media.app
