#!/bin/bash
# Build behistun-kc, the keychain data helper (ppcx's svc.c talks to it): arm64, like ppcx.
# usage: src/kchelper/build.sh [OUT]   (default: bin/behistun-kc); installed as native/behistun-kc
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
OUT="${1:-$HERE/../../bin/behistun-kc}"
clang -O2 -arch arm64 -mmacosx-version-min=11.0 -Wno-deprecated-declarations -o "$OUT" "$HERE/behistun-kc.c" -framework Security -framework CoreFoundation
echo "built $OUT ($(lipo -archs "$OUT"))"
# then record the sources it was built from: tools/binstamp.sh --update behistun-kc
