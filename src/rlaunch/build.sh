#!/bin/bash
# Build rlaunch, the native stub used by patched apps and launcher apps: arm64, like ppcx.
# usage: src/rlaunch/build.sh [OUT]   (default: bin/rlaunch)
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
OUT="${1:-$HERE/../../bin/rlaunch}"
clang -O2 -arch arm64 -mmacosx-version-min=11.0 -o "$OUT" "$HERE/rlaunch.c" -framework Carbon -framework CoreFoundation
echo "built $OUT ($(lipo -archs "$OUT"))"
# then record the sources it was built from: tools/binstamp.sh --update rlaunch
