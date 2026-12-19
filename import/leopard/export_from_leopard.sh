#!/bin/bash
# export_from_leopard.sh [-o OUTPUT.zip]
#
# Run on a Mac running Mac OS X 10.5 Leopard (PowerPC or Intel). Copies the PowerPC part of this Mac's
# ProKit (Apple's private UI framework that iDVD 7 needs) into Behistun-Leopard-ProKit.zip on the Desktop,
# for Behistun Setup's "iDVD Support" step on the Apple silicon Mac. Nothing on this Mac is changed.
# Uses only tools Leopard ships with (bash 3.2, ditto, file, PlistBuddy).
OUT="$HOME/Desktop/Behistun-Leopard-ProKit.zip"
while [ $# -gt 0 ]; do
  case "$1" in
    -o) OUT="$2"; shift 2;;
    *) echo "error: unknown option $1"; exit 1;;
  esac
done
say() { echo "==> $*"; }
V=$(sw_vers -productVersion 2>/dev/null); B=$(sw_vers -buildVersion 2>/dev/null)
case "$V" in 10.5*) ;; *) echo "error: this Mac runs Mac OS X ${V:-(unknown)}, not 10.5 Leopard"; exit 1;; esac
SRC="${PROKIT_SRC:-/System/Library/PrivateFrameworks/ProKit.framework}"   # (PROKIT_SRC: for testing)
[ -f "$SRC/Versions/A/ProKit" ] || { echo "error: this Mac has no ProKit ($SRC)"; exit 1; }
file "$SRC/Versions/A/ProKit" | grep -q "ppc" || { echo "error: this Mac's ProKit has no PowerPC part"; exit 1; }
PV=$(/usr/libexec/PlistBuddy -c "Print :CFBundleShortVersionString" "$SRC/Versions/A/Resources/Info.plist" 2>/dev/null)
echo "   Mac OS X $V ($B), ProKit ${PV:-?}"

W="$(mktemp -d "${TMPDIR:-/tmp}/behistun-leopard-export.XXXXXX")" || exit 1
trap 'rm -rf "$W"' EXIT
D="$W/Behistun-Leopard-ProKit"
mkdir -p "$D"
say "Copying ProKit (its PowerPC part)"
/usr/bin/ditto --arch ppc "$SRC" "$D/ProKit.framework" || { echo "error: ProKit could not be copied"; exit 1; }
{ echo "ProductVersion=$V"; echo "ProductBuildVersion=$B"; echo "ProKitVersion=$PV"; echo "Exported=$(date)"; } > "$D/export-info.txt"
say "Writing $(basename "$OUT")"
rm -f "$OUT"
/usr/bin/ditto -c -k --sequesterRsrc --keepParent "$D" "$OUT" || { echo "error: $OUT could not be written"; exit 1; }
say "Done: $OUT ($(du -h "$OUT" | cut -f1 | tr -d ' '))"
