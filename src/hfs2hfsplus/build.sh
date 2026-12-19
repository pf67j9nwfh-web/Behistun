#!/bin/bash
# build bin/hfs2hfsplus (an HFS "Mac OS Standard" image -> HFS+ image converter; hfs2hfsplus.c)
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
clang -O2 -Wall -arch arm64 -mmacosx-version-min=11.0 -framework CoreFoundation -o "$HERE/../../bin/hfs2hfsplus" "$HERE/hfs2hfsplus.c"
echo "built bin/hfs2hfsplus"
