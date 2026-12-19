#!/bin/bash
# Build bin/libppcexec.dylib (arm64 + arm64e, and x86_64): loaded by ROOT/native/bash so that shell scripts
# started by PowerPC programs can run PowerPC tools (see ppcexec.c). ROOT/native/bash is /bin/bash's
# arm64e part signed ad hoc (install.sh). The x86_64 slice is for Intel tools such a script starts on a Mac
# with Rosetta 2: they inherit DYLD_INSERT_LIBRARIES, and dyld refuses a library without their slice.
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
OUT="${1:-$HERE/../../bin/libppcexec.dylib}"
clang -O2 -arch arm64 -arch arm64e -arch x86_64 -mmacosx-version-min=11.0 -dynamiclib -install_name libppcexec.dylib \
      -o "$OUT" "$HERE/ppcexec.c"
echo "built $OUT"
# then record the sources it was built from: tools/binstamp.sh --update libppcexec.dylib
