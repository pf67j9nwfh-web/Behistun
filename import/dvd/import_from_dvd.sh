#!/bin/bash
# import_from_dvd.sh - make the Snow Leopard export from a Mac OS X 10.6 install DVD (the disc, or an .iso/.dmg
# image of it) and Apple's 10.6.8 updates. Behistun Setup runs it (the Snow Leopard and Updates steps); it
# needs no Command Line Tools and no Python of this Mac: the export is collected by Snow Leopard's own Python,
# unpacked from the disc, run with ppcx.
#
#   import_from_dvd.sh --dvd DISC --updates DIR [--work DIR] [--keep] [OUTPUT.tar.gz]
#
#   --dvd DISC     the install disc image, or the mounted disc (/Volumes/Mac OS X Install DVD)
#   --updates DIR  a folder holding Apple's 10.6.8 updates (the files listed in updates.tsv; Behistun Setup
#                  downloads them into ~/Behistun Downloads/Snow Leopard 10.6.8 Updates)
#   --work DIR     where the disc is unpacked (about 12 GB; default ~/Library/Caches/Behistun-DVD, removed
#                  at the end unless --keep)
#   OUTPUT         the export (default ~/Desktop/Behistun-SL-export.tar.gz), for install.sh
#
# What it does: 1. unpacks the disc's system packages, then the updates over them (xar, cpio, ditto: nothing
# is installed and nothing on this Mac changes); 2. collects what Behistun needs with export_from_sl.py
# --root, as on a Snow Leopard Mac. Progress lines start with "==> " (Behistun Setup shows them).
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
DVD=; UPD=; WORK=; KEEP=0; OUT=
while [ $# -gt 0 ]; do
  case "$1" in
    --dvd) DVD="$2"; shift 2;;
    --updates) UPD="$2"; shift 2;;
    --work) WORK="$2"; shift 2;;
    --keep) KEEP=1; shift;;
    -h|--help) sed -n '2,19p' "$0" | sed 's/^# \{0,1\}//'; exit 0;;
    -*) echo "error: unknown option $1"; exit 1;;
    *) OUT="$1"; shift;;
  esac
done
OUT="${OUT:-$HOME/Desktop/Behistun-SL-export.tar.gz}"
case "$OUT" in /*) ;; *) OUT="$PWD/$OUT";; esac
[ -n "$DVD" ] || { echo "error: no install disc given (--dvd)"; exit 1; }
[ -n "$UPD" ] && [ -d "$UPD" ] || { echo "error: no folder of Snow Leopard updates given (--updates)"; exit 1; }
LIST="$HERE/updates.tsv"
EXPORTPY="$HERE/../sl/export_from_sl.py"; [ -f "$EXPORTPY" ] || EXPORTPY="$HERE/export_from_sl.py"
MANIFEST="$HERE/../manifest.tsv.gz"; [ -f "$MANIFEST" ] || MANIFEST="$HERE/manifest.tsv.gz"
for f in "$LIST" "$EXPORTPY" "$MANIFEST"; do [ -f "$f" ] || { echo "error: $(basename "$f") is missing from Behistun's Setup files"; exit 1; }; done
# ppcx, to run Snow Leopard's Python: Behistun's Setup files (Setup/bin/ppcx), an install, or $PPCX
PPCX="${PPCX:-}"
for p in "$HERE/../../bin/ppcx" /Library/Behistun/ppcx "$HOME/Library/Behistun/ppcx"; do [ -n "$PPCX" ] || { [ -x "$p" ] && PPCX="$p"; }; done
[ -x "$PPCX" ] || { echo "error: ppcx is missing from Behistun's Setup files"; exit 1; }

say() { echo "==> $*"; }
size_of() { stat -L -f %z "$1" 2>/dev/null || echo 0; }   # -L: Setup hands over the updates as symlinks

say "Checking for Snow Leopard Updates Present"
missing=0
while IFS=$'\t' read -r name size url; do
  case "$name" in ''|'#'*) continue;; esac
  if [ "$(size_of "$UPD/$name")" != "$size" ]; then echo "   missing or incomplete: $name"; missing=1; fi
done < "$LIST"
[ $missing = 0 ] || { echo "error: some Snow Leopard updates are missing or incomplete (listed above)"; exit 1; }

mkdir -p "$(dirname "$OUT")"
DEFWORK=0; [ -n "$WORK" ] || { WORK="$HOME/Library/Caches/Behistun-DVD"; DEFWORK=1; }
mkdir -p "$WORK"; WORK="$(cd "$WORK" && pwd -P)"
avail=$(df -k "$WORK" | awk 'NR==2 {print $4}')
[ "${avail:-0}" -ge 12000000 ] || { echo "error: about 12 GB of free space is needed in $WORK"; exit 1; }
MNT=; ATTACHED=; DONE=0
cleanup() {
  [ -n "$ATTACHED" ] && hdiutil detach -quiet "$ATTACHED" 2>/dev/null || true
  [ $KEEP = 1 ] || rm -rf "$WORK/root" "$WORK/export" "$WORK/x" "$WORK/attach.plist"
  [ $KEEP = 1 ] || [ $DEFWORK = 0 ] || [ $DONE = 0 ] || rm -rf "$WORK"
}
trap cleanup EXIT

say "Opening the Snow Leopard install disc"
if [ -d "$DVD" ]; then MNT="$DVD"
else
  [ -f "$DVD" ] || { echo "error: $DVD not found"; exit 1; }
  plist="$WORK/attach.plist"
  hdiutil attach -nobrowse -readonly -noverify -mountrandom /tmp -plist "$DVD" > "$plist" 2> "$plist.err" ||
    { echo "error: $(basename "$DVD") could not be opened: $(tail -1 "$plist.err")"; exit 1; }   # (hdiutil's own warnings stay out of Setup's log)
  i=0
  while e=$(/usr/libexec/PlistBuddy -c "Print :system-entities:$i" "$plist" 2>/dev/null); do
    m=$(/usr/libexec/PlistBuddy -c "Print :system-entities:$i:mount-point" "$plist" 2>/dev/null || true)
    d=$(/usr/libexec/PlistBuddy -c "Print :system-entities:$i:dev-entry" "$plist" 2>/dev/null || true)
    [ -n "$ATTACHED" ] || ATTACHED="${d%s[0-9]*}"
    [ -n "$m" ] && [ -d "$m/System/Installation/Packages" ] && MNT="$m"
    i=$((i + 1))
  done
fi
PK="$MNT/System/Installation/Packages"
[ -n "$MNT" ] && [ -d "$PK" ] || { echo "error: $(basename "$DVD") is not a Mac OS X install disc"; exit 1; }
[ -f "$PK/BaseSystem.pkg" ] && [ -f "$PK/Essentials.pkg" ] || { echo "error: $(basename "$DVD") is not a Mac OS X 10.6 Snow Leopard install disc"; exit 1; }
echo "   $MNT"

# the disc's packages, in order (missing ones are skipped: discs differ a little), then the updates
DVD_PKGS="BaseSystem Essentials BSD AdditionalEssentials AdditionalFonts AdditionalSpeechVoices AsianLanguagesSupport
X11User Java MediaFiles QuickTimePlayer7 Safari Mail iCal iChat AddressBook Automator DVDPlayer iTunes iPodSupport
OxfordDictionaries MigrationAssistant PodcastCapture BootCamp BrazilianPortuguese Danish Dutch Finnish French German
Italian Japanese Korean Norwegian Polish Portuguese Russian SimplifiedChinese Spanish Swedish TraditionalChinese"
packages() {
  for p in $DVD_PKGS; do [ -f "$PK/$p.pkg" ] && echo "$PK/$p.pkg"; done
  while IFS=$'\t' read -r name size url; do case "$name" in ''|'#'*) ;; *) echo "$UPD/$name";; esac; done < "$LIST"
}

say "Unpacking Snow Leopard from the disc and the updates (5–15 minutes)"
R="$WORK/root"; rm -rf "$R"; mkdir -p "$R"
packages | while IFS= read -r p; do
  rm -rf "$WORK/x"; mkdir -p "$WORK/x"
  ( cd "$WORK/x" && xar -xf "$p" Payload 2>/dev/null ) || { echo "error: $(basename "$p") could not be opened"; exit 1; }
  if [ -f "$WORK/x/Payload" ]; then
    # Each package into a folder of its own, its ._ files (Finder info, resource forks) merged there, then
    # over the tree with ditto (which carries them): unpacked straight over the tree, an update's
    # ._CarbonLib was applied to the old CarbonLib, which its new CarbonLib then replaced (cpio and tar
    # take ._ entries as the metadata of a file already there), and CFM's libraries lost their forks.
    mkdir -p "$WORK/x/root"
    ( cd "$WORK/x/root" && gunzip -c "$WORK/x/Payload" | cpio -idm --quiet 2>>"$WORK/cpio.log" ) || true
    rm -f "$WORK/x/Payload"
    dot_clean -m "$WORK/x/root" 2>/dev/null || true
    ditto "$WORK/x/root" "$R" 2>>"$WORK/cpio.log" || true
    echo "   $(basename "$p")"
  fi
done
rm -rf "$WORK/x"
[ -d "$R/System/Library/Frameworks/Carbon.framework" ] || { echo "error: the unpacked files are not a Snow Leopard system"; exit 1; }
dot_clean -m "$R" 2>/dev/null || true

say "Collecting the files Behistun needs"
rm -rf "$WORK/export"
P="$R/System/Library/Frameworks/Python.framework/Versions/2.6"
# Snow Leopard's own Python, its PowerPC code run by ppcx in the unpacked system (as ROOT/rpython does later)
PPCX_ROOT="$R" PYTHONHOME="$P" PPCX_PREBRIDGE_DYLD=1 PPCX_NO_FONTWATCH=1 \
  "$PPCX" "$P/bin/python2.6" "$EXPORTPY" "$MANIFEST" "$WORK/export" --root "$R"
[ -d "$WORK/export/root/System/Library/Frameworks/Carbon.framework" ] || { echo "error: the files could not be collected"; exit 1; }
rm -rf "$R"

say "Packing the Snow Leopard files"
( cd "$WORK/export" && cp mismatch.txt missing.txt root/ 2>/dev/null
  printf 'ProductName:\tMac OS X (from install DVD + 10.6.8 updates)\nProductVersion:\t10.6.8\nSource:\t%s\n' "$(basename "$DVD")" > root/sl_version.txt
  tar czf "$OUT" -C root . )
ls -lh "$OUT"
[ $KEEP = 1 ] || rm -rf "$WORK/export"
DONE=1
say "Snow Leopard files ready: $OUT"
