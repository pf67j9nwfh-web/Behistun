#!/bin/bash
# Developer tool: write import/expected.sha1 - checksums install.sh verifies after patching:
# every patched file (and .prebridge) and the gtb overlay binaries.
# usage: tools/mkexpected.sh [WORKROOT]   (default /Library/Behistun)
set -e
W="${1:-/Library/Behistun}"
[ -d "$W/gtb" ] || { echo "usage: tools/mkexpected.sh [WORKROOT]   (no folder gtb in $W)" >&2; exit 2; }   # (before the list is overwritten)
R="$(cd "$(dirname "$0")/.." && pwd)"
cd "$R/import/patches"
{
  find . -name '*.rpatch' ! -name '*.alt[0-9]*.rpatch' | sed 's#^\./##; s#\.rpatch$##' | sort | while IFS= read -r rel; do
    (cd "$W" && shasum "$rel")
  done
  (cd "$W" && find gtb -type f ! -name '*.prebridge' | sort | while IFS= read -r f; do shasum "$f"; done)
} > "$R/import/expected.sha1"
wc -l "$R/import/expected.sha1"
