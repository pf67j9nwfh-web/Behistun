#!/bin/bash
# import_prokit.sh --dvd LEOPARD-DISC --root BEHISTUN-ROOT [--remove]
# import_prokit.sh --export Behistun-Leopard-ProKit.zip|FOLDER --root BEHISTUN-ROOT
#
# (--dvd given an export from a Leopard Mac, made by its Leopard Export Kit, is taken as --export.)
#
# Adds the PowerPC ProKit (Apple's private UI framework for its pro and iLife apps) to an installed
# Behistun, from a Mac OS X 10.5 Leopard install disc (an .iso/.dmg image, or the mounted disc).
# Snow Leopard's ProKit is Intel-only, so PowerPC apps that link it (iDVD 7) cannot start without it;
# Leopard's ProKit 4.x still has a PowerPC (G4) part. Behistun Setup runs this as its optional
# "iDVD Support" step; it works with Snow Leopard's Python-free tools only (hdiutil, xar, cpio, ditto).
#
# Only ProKit is taken from the disc (from Essentials.pkg), thinned to its PowerPC part. Snow Leopard's
# own ProKit is kept next to it as ProKit.framework.snowleopard; --remove puts it back.
set -o pipefail
DVD=; EXPORT=; ROOT=; REMOVE=0
while [ $# -gt 0 ]; do
  case "$1" in
    --dvd) DVD="$2"; shift 2;;
    --export) EXPORT="$2"; shift 2;;
    --root) ROOT="$2"; shift 2;;
    --remove) REMOVE=1; shift;;
    *) echo "error: unknown option $1"; exit 1;;
  esac
done
[ -n "$ROOT" ] && [ -d "$ROOT/System/Library/PrivateFrameworks" ] || { echo "error: Behistun is not installed in ${ROOT:-(no --root given)}"; exit 1; }
PF="$ROOT/System/Library/PrivateFrameworks"
MARK="$ROOT/leopard-prokit.txt"
say() { echo "==> $*"; }

if [ $REMOVE = 1 ]; then
  [ -d "$PF/ProKit.framework.snowleopard" ] || { echo "Snow Leopard's ProKit is already in place."; exit 0; }
  rm -rf "$PF/ProKit.framework" && mv "$PF/ProKit.framework.snowleopard" "$PF/ProKit.framework" && rm -f "$MARK"
  echo "Snow Leopard's ProKit is back."; exit 0
fi
# an export from a Leopard Mac: a .zip, or the folder it unzips to (ProKit.framework + export-info.txt)
case "$DVD" in *.zip|*.ZIP) EXPORT="$DVD"; DVD=;; esac
[ -n "$DVD" ] && [ -f "$DVD/export-info.txt" ] && { EXPORT="$DVD"; DVD=; }
[ -n "$DVD$EXPORT" ] || { echo "error: no Leopard install disc (--dvd) or export (--export) given"; exit 1; }

W="$(mktemp -d "${TMPDIR:-/tmp}/behistun-leopard.XXXXXX")"
ATTACHED=
cleanup() { [ -n "$ATTACHED" ] && hdiutil detach -quiet "$ATTACHED" 2>/dev/null; rm -rf "$W"; }
trap cleanup EXIT

if [ -n "$EXPORT" ]; then
  say "Opening the export from a Leopard Mac"
  if [ -d "$EXPORT" ]; then E="$EXPORT"
  else
    [ -f "$EXPORT" ] || { echo "error: $(basename "$EXPORT") not found"; exit 1; }
    mkdir -p "$W/zip" && /usr/bin/ditto -x -k "$EXPORT" "$W/zip" || { echo "error: $(basename "$EXPORT") could not be unzipped"; exit 1; }
    E=$(find "$W/zip" -maxdepth 2 -name export-info.txt | head -1); E=${E%/export-info.txt}
  fi
  [ -f "$E/export-info.txt" ] || { echo "error: $(basename "$EXPORT") is not an export made by the Leopard Export Kit"; exit 1; }
  V=$(sed -n 's/^ProductVersion=//p' "$E/export-info.txt"); B=$(sed -n 's/^ProductBuildVersion=//p' "$E/export-info.txt")
  case "$V" in 10.5*) ;; *) echo "error: $(basename "$EXPORT") was not made on Mac OS X 10.5 Leopard${V:+ (it is $V)}"; exit 1;; esac
  SRC="$E/ProKit.framework"
  echo "   Mac OS X $V ($B)"
else
  say "Opening the Leopard install disc"
  if [ -d "$DVD" ]; then MNT="$DVD"
  else
    [ -f "$DVD" ] || { echo "error: $(basename "$DVD") not found"; exit 1; }
    hdiutil attach -nobrowse -readonly -noverify -mountrandom /tmp -plist "$DVD" > "$W/attach.plist" 2> "$W/attach.err" ||
      { echo "error: $(basename "$DVD") could not be opened: $(tail -1 "$W/attach.err")"; exit 1; }
    i=0; MNT=
    while /usr/libexec/PlistBuddy -c "Print :system-entities:$i" "$W/attach.plist" >/dev/null 2>&1; do
      m=$(/usr/libexec/PlistBuddy -c "Print :system-entities:$i:mount-point" "$W/attach.plist" 2>/dev/null || true)
      d=$(/usr/libexec/PlistBuddy -c "Print :system-entities:$i:dev-entry" "$W/attach.plist" 2>/dev/null || true)
      case "$d" in /dev/disk*s*) ;; /dev/disk*) ATTACHED="$d";; esac
      [ -n "$m" ] && [ -z "$MNT" ] && MNT="$m"
      i=$((i + 1))
    done
    [ -n "$MNT" ] || { echo "error: $(basename "$DVD") has no volume to open"; exit 1; }
  fi
  V=$(/usr/libexec/PlistBuddy -c "Print :ProductVersion" "$MNT/System/Library/CoreServices/SystemVersion.plist" 2>/dev/null)
  B=$(/usr/libexec/PlistBuddy -c "Print :ProductBuildVersion" "$MNT/System/Library/CoreServices/SystemVersion.plist" 2>/dev/null)
  PKG="$MNT/System/Installation/Packages/Essentials.pkg"
  case "$V" in 10.5*) ;; *) echo "error: $(basename "$DVD") is not a Mac OS X 10.5 Leopard install disc${V:+ (it is $V)}"; exit 1;; esac
  [ -e "$PKG" ] || { echo "error: the disc has no Essentials package (an Apple restore disc for one Mac model?)"; exit 1; }
  echo "   Mac OS X $V ($B)"

  say "Taking ProKit from the disc"
  mkdir -p "$W/pkg" "$W/x"
  if [ -d "$PKG" ]; then                     # (a bundle package: Contents/Archive.pax.gz)
    ( cd "$W/x" && gunzip -c "$PKG/Contents/Archive.pax.gz" | cpio -id './System/Library/PrivateFrameworks/ProKit.framework*' 2>/dev/null )
  else                                       # (a flat package, as on the retail discs)
    ( cd "$W/pkg" && xar -xf "$PKG" Payload ) || { echo "error: the Essentials package could not be read"; exit 1; }
    ( cd "$W/x" && gunzip -c "$W/pkg/Payload" | cpio -id './System/Library/PrivateFrameworks/ProKit.framework*' 2>/dev/null )
  fi
  SRC="$W/x/System/Library/PrivateFrameworks/ProKit.framework"
fi
[ -f "$SRC/Versions/A/ProKit" ] || { echo "error: ${EXPORT:+the export }${DVD:+this disc }has no ProKit"; exit 1; }
file "$SRC/Versions/A/ProKit" | grep -q "ppc" || { echo "error: this ProKit has no PowerPC part"; exit 1; }
PV=$(/usr/libexec/PlistBuddy -c "Print :CFBundleShortVersionString" "$SRC/Versions/A/Resources/Info.plist" 2>/dev/null)

say "Installing ProKit $PV for PowerPC apps"
rm -rf "$W/thin"; /usr/bin/ditto --arch ppc "$SRC" "$W/thin/ProKit.framework" || { echo "error: ProKit could not be thinned"; exit 1; }
if [ -d "$PF/ProKit.framework" ] && [ ! -d "$PF/ProKit.framework.snowleopard" ] && [ ! -f "$MARK" ]; then
  mv "$PF/ProKit.framework" "$PF/ProKit.framework.snowleopard" || exit 1
fi
rm -rf "$PF/ProKit.framework.new" && /usr/bin/ditto "$W/thin/ProKit.framework" "$PF/ProKit.framework.new" &&
  rm -rf "$PF/ProKit.framework" && mv "$PF/ProKit.framework.new" "$PF/ProKit.framework" || { echo "error: ProKit could not be installed"; exit 1; }
chmod -R go-w "$PF/ProKit.framework" 2>/dev/null
printf 'ProKit %s from Mac OS X %s (%s), %s\n' "$PV" "$V" "$B" "$(date)" > "$MARK"; chmod 644 "$MARK"   # (Setup reads it as the user)
say "ProKit for PowerPC apps is installed (from Mac OS X $V${EXPORT:+, exported from a Leopard Mac})"
