#!/bin/bash
# build.sh [BEHISTUN-DEV]: bin/xcode3 (lipo for this Mac; arch, ruby and python with Xcode 3's compiler in the 64-bit subsystem)
set -e; H="$(cd "$(dirname "$0")" && pwd)"; O="$H/../../bin/xcode3"; D="${1:-/Library/Behistun/behistun-dev}"; mkdir -p "$O"
xcrun clang -arch arm64 -mmacosx-version-min=11.0 -O2 -Wall -o "$O/lipo" "$H/lipo.c"; codesign -f -s - "$O/lipo"
G="$D gcc-4.0 -w -arch ppc -isysroot /Developer/SDKs/MacOSX10.5.sdk -mmacosx-version-min=10.5 -O1"
$G -o "$O/arch" "$H/arch.c"; $G -DRUBY -framework Ruby -o "$O/ruby" "$H/interp.c"; $G -framework Python -o "$O/python" "$H/interp.c"
echo "built $O"
