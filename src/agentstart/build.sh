#!/bin/bash
# bin/Behistun. Read the comment in Behistun.c first: the released file must stay as it is.
cd "$(dirname "$0")/../.." || exit 1
[ -z "$REBUILD" ] && [ -e bin/Behistun ] && { echo "bin/Behistun must not change (REBUILD=1 to do it anyway)"; exit 1; }
clang -arch arm64 -mmacosx-version-min=11.0 -Os -Wall -o bin/Behistun src/agentstart/Behistun.c && strip bin/Behistun && codesign -f -s - -i io.github.behistun.agent bin/Behistun
