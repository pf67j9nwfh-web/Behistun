#!/bin/bash
# build_metal_gl.sh [OUTDIR] - the libraries behind ppcx's Metal GL path (translator/src/glmetal.c):
#   libgl4es.dylib   gl4es (MIT, github.com/ptitSeb/gl4es) at a pinned commit, with
#                    third_party/gl4es/behistun.patch, built for x86_64 without cmake
#   libEGL.dylib, libGLESv2.dylib
#                    ANGLE (BSD) with its Metal backend, taken from a pinned Electron release
#                    for macOS x64 (the copy Chromium ships)
# and the same three for arm64 in OUTDIR/arm64 (ppcx's Metal path, translator/src/glmetal.c; Electron's
# darwin-arm64 release). OUTDIR defaults to ./build/metal-gl; install with
#   sudo mkdir -p /Library/Behistun/gl/arm64 && sudo cp OUTDIR/*.dylib /Library/Behistun/gl/ &&
#   sudo cp OUTDIR/arm64/*.dylib /Library/Behistun/gl/arm64/
# Needs the Command Line Tools, git, curl and unzip; downloads about 205 MB.
# The release carries the arm64 three in bin/gl/arm64 (third_party/README.md: licenses and how to update).
set -e
HERE="$(cd "$(dirname "$0")/.." && pwd)"
OUT="${1:-$HERE/build/metal-gl}"
GL4ES_COMMIT=8b1a3da5d2331d0f88b70be25963182d46eed857
ELECTRON=33.2.0
WORK="$OUT/src"
mkdir -p "$WORK" "$OUT"
cd "$WORK"
if [ ! -d gl4es ]; then
  git clone -q https://github.com/ptitSeb/gl4es.git
  (cd gl4es && git checkout -q $GL4ES_COMMIT && git apply "$HERE/third_party/gl4es/behistun.patch")
fi
cd gl4es
mkdir -p "$WORK/obj"
SRCS="$(ls src/gl/*.c src/gl/math/*.c src/gl/wrap/*.c) src/glx/hardext.c src/glx/lookup.c src/glx/utils.c"
CF="-arch x86_64 -O2 -fPIC -w -std=gnu99 -Iinclude -Isrc -Isrc/gl -Isrc/util -Isrc/glx -DNOX11 -DNOEGL -DDEFAULT_ES=2 -DNO_GBM"
for s in $SRCS; do
  o="$WORK/obj/$(echo $s | tr / _ | sed 's/\.c$/.o/')"
  [ -f "$o" ] && [ "$o" -nt "$s" ] || clang $CF -c "$s" -o "$o" &
  while [ "$(jobs -r | wc -l)" -ge 8 ]; do sleep 0.2; done
done
wait
clang -arch x86_64 -dynamiclib -o "$OUT/libgl4es.dylib" "$WORK"/obj/*.o -install_name @rpath/libgl4es.dylib -lm
cd "$WORK"
if [ ! -f "$OUT/libGLESv2.dylib" ]; then
  curl -sfL -o electron.zip "https://github.com/electron/electron/releases/download/v$ELECTRON/electron-v$ELECTRON-darwin-x64.zip"
  unzip -j -o -q electron.zip "*/Libraries/libEGL.dylib" "*/Libraries/libGLESv2.dylib" -d "$OUT"
  rm -f electron.zip
fi
# arm64
mkdir -p "$OUT/arm64" "$WORK/obj-arm64"
cd "$WORK/gl4es"
for s in $SRCS; do
  o="$WORK/obj-arm64/$(echo $s | tr / _ | sed 's/\.c$/.o/')"
  [ -f "$o" ] && [ "$o" -nt "$s" ] || clang ${CF/-arch x86_64/-arch arm64} -c "$s" -o "$o" &
  while [ "$(jobs -r | wc -l)" -ge 8 ]; do sleep 0.2; done
done
wait
clang -arch arm64 -dynamiclib -o "$OUT/arm64/libgl4es.dylib" "$WORK"/obj-arm64/*.o -install_name @rpath/libgl4es.dylib -lm
cd "$WORK"
if [ ! -f "$OUT/arm64/libGLESv2.dylib" ]; then
  curl -sfL -o electron-arm64.zip "https://github.com/electron/electron/releases/download/v$ELECTRON/electron-v$ELECTRON-darwin-arm64.zip"
  unzip -j -o -q electron-arm64.zip "*/Libraries/libEGL.dylib" "*/Libraries/libGLESv2.dylib" -d "$OUT/arm64"
  rm -f electron-arm64.zip
fi
echo "built $OUT: $(cd "$OUT" && ls *.dylib | tr '\n' ' ')"
