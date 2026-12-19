#!/bin/bash
# export_from_sl.sh - run on a Mac with Mac OS X 10.6 Snow Leopard.
#
# Copies the Snow Leopard system files that Behistun needs (PowerPC slices of the
# frameworks, fonts, ...) into one archive that you then copy to your
# Apple silicon Mac and drag into Behistun Setup. Apple's files are never part of the repository: they come
# from your own Snow Leopard installation.
#
# usage: ./export_from_sl.sh [OUTPUT.tar.gz]      (default: ~/Desktop/Behistun-SL-export.tar.gz)
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
OUT="${1:-$HOME/Desktop/Behistun-SL-export.tar.gz}"
WORK="${TMPDIR:-/tmp}/behistun-sl-export.$$"

ver=$(sw_vers -productVersion)
case "$ver" in
  10.6|10.6.*) ;;
  *) echo "This script must run on Mac OS X 10.6 Snow Leopard (this is $ver)."; exit 1;;
esac
[ "$ver" = "10.6.8" ] || echo "Note: made for 10.6.8; on $ver some files may differ (they are listed at the end)."

avail=$(df -k "$(dirname "$OUT")" | awk 'NR==2 {print $4}')
if [ "${avail:-0}" -lt 6000000 ]; then
  echo "Need about 6 GB free next to $OUT (3.3 GB of files plus the archive)."; exit 1
fi

echo "Collecting files into $WORK (about 3.3 GB, 115,000 files; takes 5-15 minutes)..."
mkdir -p "$WORK"
trap 'rm -rf "$WORK"' EXIT
MANIFEST="$HERE/../manifest.tsv.gz"; [ -f "$MANIFEST" ] || MANIFEST="$HERE/manifest.tsv.gz"   # repository / Export Kit
/usr/bin/python "$HERE/export_from_sl.py" "$MANIFEST" "$WORK"

echo "Writing $OUT ..."
( cd "$WORK" && cp mismatch.txt missing.txt root/ 2>/dev/null; sw_vers > root/sl_version.txt
  # UTF-8 locale: in the C locale (an ssh session, a .command) tar stored non-ASCII names (the
  # Japanese and Chinese fonts) so that they came out mangled on extraction (tools/fix_names.py)
  LANG=en_US.UTF-8 LC_ALL=en_US.UTF-8 tar czf "$OUT" -C root . )
ls -lh "$OUT"
echo
echo "Done. Copy $(basename "$OUT") to your Apple silicon Mac and choose it in Behistun Setup"
echo "(Behistun Launcher > File > Behistun Setup)."
