#!/bin/bash
# export_leopard64.sh [-o OUTPUT.tar.gz]
#
# Run on a Mac running Mac OS X 10.5 Leopard (PowerPC or Intel). Copies the Leopard files that the Behistun Subsystem
# for 64-bit PowerPC Mac OS X needs, their 32-bit and 64-bit PowerPC parts, into Behistun-Leopard-export.tar.gz on the
# Desktop. In Behistun Setup it takes the place of the Leopard install disc: Apple's updates come on top there, so any
# 10.5 will do and the result is the same. Nothing on this Mac is changed.
#
# The .bom files name what is copied (made by tools/mkleopardbom.sh from a disc's import): only Mac OS X's own files,
# none of the person's, and no settings (Library/Preferences). Uses only tools Leopard ships with.
export PATH=/usr/bin:/bin:/usr/sbin:/sbin LANG=en_US.UTF-8 LC_ALL=en_US.UTF-8     # (UTF-8: tar mangles the Japanese font names otherwise)
HERE="$(cd "$(dirname "$0")" && pwd)"; OUT="$HOME/Desktop/Behistun-Leopard-export.tar.gz"
while [ $# -gt 0 ]; do
  case "$1" in
    -o) OUT="$2"; shift 2;;
    *) echo "error: unknown option $1"; exit 1;;
  esac
done
say() { echo "==> $*"; }
fail() { echo "error: $*"; exit 1; }
V=$(sw_vers -productVersion 2>/dev/null)
case "$V" in 10.5*) ;; *) fail "this Mac runs Mac OS X ${V:-(unknown)}, not 10.5 Leopard";; esac
D="$(dirname "$OUT")"; W="$D/.behistun-leopard-export.$$"
[ "$(df -k "$D" | awk 'NR==2 {print $4}')" -ge 6500000 ] || fail "about 6.5 GB of free space is needed on the disk containing $D"
mkdir -p "$W/root/System" || fail "$D can't be written to"
trap 'chmod -RN "$W"; chmod -R u+rwX "$W"; rm -rf "$W"' EXIT; trap 'exit 1' INT TERM HUP
echo "   Mac OS X $V ($(sw_vers -buildVersion))"
n=0
for d in usr Library System/Library; do
  n=$((n + 1)); say "Copying /$d ($n of 3)"
  gunzip -c "$HERE/$(echo "$d" | tr / _).bom.gz" > "$W/bom" || fail "this kit is not complete: copy the whole folder again"
  # (a few files only root may read, such as the printer system's: not needed. What must be there is checked below)
  ditto --arch ppc --arch ppc64 --bom "$W/bom" "/$d" "$W/root/$d" 2>> "$W/errors"
done
grep -q "No space left" "$W/errors" && fail "the disk is full"
R="$W/root"; for f in usr/lib/libSystem.B.dylib usr/lib/dyld usr/sbin/pboard usr/sbin/distnoted System/Library/Frameworks/Cocoa.framework/Versions/A/Cocoa; do
  [ -f "$R/$f" ] || fail "/$f could not be copied"; done
file "$R/usr/lib/libSystem.B.dylib" | grep -q ppc64 || fail "this Mac's system files have no 64-bit PowerPC parts"
chmod -RN "$R"      # (/Library can't be deleted, says its access control list, and a copy keeps that)
chmod -R u+rwX "$R"; sw_vers > "$R/leopard_version.txt"
say "Writing $(basename "$OUT") (the longest step)"
# (that file first: Behistun Setup knows the export by it)
tar czf "$W/x.tar.gz" -C "$R" leopard_version.txt System Library usr && mv -f "$W/x.tar.gz" "$OUT" || fail "$OUT could not be written"
say "Done: $OUT ($(du -h "$OUT" | cut -f1 | tr -d ' '))"
