#!/bin/bash
# install.sh - install Behistun from a Snow Leopard export. For Apple silicon Macs with
# macOS 11 or later (developed on macOS 27 Golden Gate). ppcx, the native PowerPC translator (bin/ppcx,
# built from translator/), runs every PowerPC program, and Snow Leopard's PowerPC Python 2.6 for this
# project's tools: neither Rosetta 2 nor any Intel library is needed.
# Behistun Setup (in Behistun Launcher) runs this with the right files; nothing here needs Terminal or
# the Command Line Tools.
#
# usage: ./install.sh SL-EXPORT.tar.gz [--root DIR] [--no-agents] [--no-apps]
#        ./install.sh --base              (only what the subsystems share, and Behistun Subsystem for Classic,
#                                         which needs no Snow Leopard; its own Setup takes Tiger and Mac OS 9.
#                                         Also after import/leopard64/import_leopard.sh, for the 64-bit subsystem)
#        ./install.sh --update            (re-install this repository's files into an existing root)
#        sudo ./install.sh SL-EXPORT --system    (for every user account; the installer package does this)
#
#   SL-EXPORT       Behistun-SL-export.tar.gz, made on Snow Leopard by import/sl/export_from_sl.sh
#                   (or on a Mac from a Snow Leopard install DVD: import/dvd)
#   --root DIR      install location (default: ~/Library/Behistun)
#   --no-agents     do not install the launchd agents for the translated helper daemons
#   --no-apps       do not install "Behistun Launcher.app" into ~/Applications
#   --system        install for all users: /Library/Behistun, /Library/LaunchAgents and
#                   /Applications/Behistun Launcher.app (run as root). Administrators can then
#                   patch apps and make launchers without a password; every user can run them.
#
# Without --system nothing here needs administrator rights. Everything goes into one folder plus
# ~/Library/LaunchAgents/com.behistun.ppc.*.plist; uninstall.sh removes both.
set -e
# (set -e ends the script without a word: say where, the log is all a user can send)
trap 'echo "error: install.sh stopped at line $LINENO (status $?): $BASH_COMMAND" >&2' ERR
umask 022   # (sudo can run this with 077: the apps and links must be readable by everyone)
REPO="$(cd "$(dirname "$0")" && pwd -P)"
ROOT="$HOME/Library/Behistun"
EXPORT=""; AGENTS=1; APPS=1; UPDATE=0; SYSTEM=0; BASE=0
while [ $# -gt 0 ]; do
  case "$1" in
    --root) ROOT="$2"; shift;;
    --no-agents) AGENTS=0;;
    --no-apps) APPS=0;;
    --update) UPDATE=1;;
    --base) BASE=1;;
    --system) SYSTEM=1; ROOT=/Library/Behistun;;
    -h|--help) sed -n '2,26p' "$0"; exit 0;;
    *) [ -z "$EXPORT" ] || { echo "error: one Snow Leopard export only ($EXPORT, $1)" >&2; exit 1; }
       EXPORT="$1";;
  esac
  shift
done
case "$ROOT" in *" "*) echo "The install folder may not contain spaces: $ROOT"; exit 1;; esac
. "$REPO/tools/macho.sh"   # macho_archs / macho_thin: no Command Line Tools needed
# The person logged in at the screen. /dev/console's owner is not reliable: on some Macs it stays root
# while someone is logged in, and the helper agents were then left unloaded until the next login (a
# fresh install's PowerPC apps had no font server and crashed in ATS). Behistun Setup passes the user.
console_user() {
  local u="${BEHISTUN_CONSOLE_USER:-}"
  [ -n "$u" ] && [ "$u" != root ] || u=$(echo "show State:/Users/ConsoleUser" | /usr/sbin/scutil 2>/dev/null | awk '/^  Name :/ {print $3; exit}')
  [ -n "$u" ] && [ "$u" != root ] && [ "$u" != loginwindow ] || u=$(stat -f %Su /dev/console 2>/dev/null)
  [ "$u" = loginwindow ] && u=root
  echo "$u"
}
say() { if [ -t 1 ]; then printf '\033[1m==> %s\033[0m\n' "$*"; else echo "==> $*"; fi; }
die() { printf 'error: %s\n' "$*" >&2; exit 1; }
if [ $SYSTEM = 1 ]; then
  [ "$(id -u)" = 0 ] || die "--system installs for every user and needs root: sudo $0 $*  (or use the installer package)"
  AGENTDIR=/Library/LaunchAgents; APPDIR=/Applications
else
  AGENTDIR="$HOME/Library/LaunchAgents"; APPDIR="$HOME/Applications"
fi

ver=$(sw_vers -productVersion)
ARCH=$(uname -m)
[ "$ARCH" = arm64 ] || die "Behistun is for Apple silicon Macs (this is $ARCH)"
case "$ver" in 10.*) die "this is macOS $ver: Behistun needs macOS 11 or later";; esac
[ -f "$REPO/bin/ppcx" ] || die "this repository has no bin/ppcx (build it: translator/build.sh, then cp translator/build/ppcx bin/)"
case "$ver" in 11*|12*|13*|14*|15*|26*) echo "note: Behistun on Apple silicon is developed on macOS 27; this is $ver";; esac
# Python 2 for this project's tools: /usr/bin/python where macOS still has it, else Snow Leopard's PowerPC
# Python 2.6 from the export, under ppcx (ROOT/rpython)
PY="$ROOT/rpython"
install_ppcx() {   # (rpython runs Snow Leopard's Python under it: before setup_python)
  install -m 755 "$REPO/bin/ppcx" "$ROOT/ppcx.new" && mv -f "$ROOT/ppcx.new" "$ROOT/ppcx"
  # the same for 64-bit PowerPC code: only Leopard's files have that, and ROOT/Leopard has a link to it (ppcx takes a
  # ppcx64 next to it for a sign that its system has 64-bit libraries)
  mkdir -p "$ROOT/native"
  install -m 755 "$REPO/bin/ppcx64" "$ROOT/native/ppcx64.new" && mv -f "$ROOT/native/ppcx64.new" "$ROOT/native/ppcx64"
  # gl4es and ANGLE (Metal) for guest OpenGL where this Mac's OpenGL has no hardware renderer (a virtual
  # machine; not loaded otherwise), with their licenses (third_party/README.md)
  if [ -d "$REPO/bin/gl/arm64" ]; then
    mkdir -p "$ROOT/gl/arm64" && cp "$REPO/bin/gl/arm64/"*.dylib "$ROOT/gl/arm64/" && chmod 644 "$ROOT/gl/arm64/"*.dylib &&
      { [ ! -f "$REPO/bin/gl/NOTICES.txt" ] || install -m 644 "$REPO/bin/gl/NOTICES.txt" "$ROOT/gl/NOTICES.txt"; }
  fi
  install -m 755 "$REPO/scripts/rpython" "$ROOT/rpython"
  mkdir -p "$ROOT/native/py26compat"
  install -m 644 "$REPO/scripts/py26compat/sitecustomize.py" "$ROOT/native/py26compat/sitecustomize.py"
  mkdir -p "$ROOT/native/py25compat"; install -m 644 "$REPO/scripts/py25compat/json.py" "$ROOT/native/py25compat/json.py"
}
setup_python() {
  install_ppcx
  "$PY" -c 'import sys, struct, gzip, plistlib' || die "Python 2 ($PY) does not run"
}

if [ $BASE = 1 ]; then
  [ -z "$EXPORT" ] && [ $UPDATE = 0 ] || die "--base takes no Snow Leopard export"
  # (with Snow Leopard's files there, --update is the one that keeps them in step)
  [ ! -d "$ROOT/System/Library/Frameworks/Carbon.framework" ] || die "$ROOT has the Mac OS X subsystem already: use --update"
  mkdir -p "$ROOT"
  install_ppcx
elif [ $UPDATE = 0 ]; then
  [ -n "$EXPORT" ] || die "give the Snow Leopard export: ./install.sh Behistun-SL-export.tar.gz"
  [ -e "$EXPORT" ] || die "$EXPORT not found"
  # A copy made without resource forks is refused before anything is replaced: CarbonLib's says that it is a library
  # (AppleWorks, Office 2004 and other CFM apps quit without it), and many fonts are nothing but their resource fork (one is looked
  # at, too: CarbonLib can come from an update).
  CL=System/Library/CFMSupport/CarbonLib; FT="System/Library/Fonts/Times LT MM"; T=$(mktemp -d "${TMPDIR:-/tmp}/behistun.XXXXXX")
  if [ -d "$EXPORT" ]; then D="$EXPORT"; else D="$T"; tar xzqf "$EXPORT" -C "$T" "./$CL" "./$FT" 2>/dev/null || true; fi
  forks=1; for f in "$CL" "$FT"; do [ ! -f "$D/$f" ] || [ -s "$D/$f/..namedfork/rsrc" ] || forks=0; done
  rm -rf "$T"
  [ $forks = 1 ] || die "the files in this copy of Snow Leopard have lost their resource forks. Choose the original disc image, or make a new export with the Snow Leopard Export Kit."
  mkdir -p "$ROOT"
  say "Unpacking the Snow Leopard files into $ROOT (3.3 GB)..."
  # (libraries that Xcode 3 brought with PowerPC code, and Snow Leopard has for Intel only, stay: import_xcode.sh)
  KEEP=$(mktemp "${TMPDIR:-/tmp}/behistun.XXXXXX")
  [ ! -f "$ROOT/xcode-manifest.txt" ] || sed -nE 's#^(System/Library/PrivateFrameworks/[^/]+\.framework)/$#./\1#p; s#^usr/lib/[^/]+\.dylib$#./&#p' "$ROOT/xcode-manifest.txt" > "$KEEP"
  if [ -d "$EXPORT" ]; then (cd "$EXPORT" && tar cf - .) | (cd "$ROOT" && tar xf - -X "$KEEP")
  else tar xzf "$EXPORT" -C "$ROOT" -X "$KEEP"; fi
  setup_python
  # exports made in the C locale have mangled non-ASCII names (Hiragino and Chinese fonts): repair them
  "$PY" "$REPO/tools/fix_names.py" "$ROOT" | tail -1
  rm -f "$ROOT/translate.decoded"   # (Rosetta's translator, in exports made for the removed Rosetta engine)
  # An export made by an older Behistun lacks files added to the manifest since (Snow Leopard's X11,
  # QuickTime codec components, the spelling service, ...): the install works, but those features do
  # not.
  nmiss=$("$PY" - "$REPO/import/manifest.tsv.gz" "$ROOT" "$KEEP" <<'PY'
import gzip, os, sys
n = 0
keep = tuple(l.strip()[2:] + '/' for l in open(sys.argv[3]))   # (Xcode 3's versions have other files)
for l in gzip.open(sys.argv[1]):
    f = l.decode('utf-8').rstrip('\n').split('\t')
    # (non-ASCII names are left out: fix_names.py repairs those, and their normalization varies)
    if len(f) > 1 and f[1] != 'optional' and not (f[0] + '/').startswith(keep) and not any(ord(c) > 127 for c in f[0]) \
       and not os.path.lexists(os.path.join(sys.argv[2], f[0])): n += 1
print(n)
PY
)
  rm -f "$KEEP"
  if [ "${nmiss:-0}" -gt 0 ] && grep -q 'install DVD' "$ROOT/sl_version.txt" 2>/dev/null; then
    # (an install DVD and the updates lack files a Snow Leopard Mac has: Python's .py sources, the
    # developer headers, X11's manual pages...)
    echo "note: $nmiss files of the reference Snow Leopard are not on the install DVD (normal: developer files, Python sources)"
  elif [ "${nmiss:-0}" -gt 0 ]; then
    echo "WARNING: $nmiss files this release needs are not in the Snow Leopard export (made by an older"
    echo "         Behistun?). X11 programs, some QuickTime codecs and spell checking will not work."
    echo "         Make a new export with this release's Snow Leopard Export Kit and install again."
  fi
  if [ -s "$ROOT/mismatch.txt" ] && grep -q 'install DVD' "$ROOT/sl_version.txt" 2>/dev/null; then
    # an install DVD's Snow Leopard is another build of many files (machine-specific discs above all)
    echo "note: $(wc -l < "$ROOT/mismatch.txt" | tr -d ' ') files come from a different 10.6 build than the reference Snow Leopard (normal for an export made from an install DVD)"
  elif [ -s "$ROOT/mismatch.txt" ]; then
    echo "warning: $(wc -l < "$ROOT/mismatch.txt" | tr -d ' ') exported files differ from the 10.6.8 build this release was made for:"
    head -5 "$ROOT/mismatch.txt" | sed 's/^/    /'
  fi

  say "Applying this project's patches to the Snow Leopard files..."
  P="$REPO/import/rpatch.py"; PD="$REPO/import/patches"; failed=0
  # A patch is made for one build of the file; X.altN.rpatch carries the same changes for another
  # 10.6.8 build (the install-DVD path: import/dvd). Files in import/optional_patches.txt are left
  # as they are when no patch fits (tools no PowerPC app needs).
  apply_patch() {   # BASE PATCH OUT REL
    "$PY" "$P" check "$1" "$2" 2>/dev/null && { "$PY" "$P" apply "$1" "$2" "$3"; return; }
    for a in "${2%.rpatch}".alt[0-9]*.rpatch; do
      [ -f "$a" ] && "$PY" "$P" check "$1" "$a" 2>/dev/null && { "$PY" "$P" apply "$1" "$a" "$3"; return; }
    done
    if grep -qxF "$4" "$REPO/import/optional_patches.txt" 2>/dev/null; then
      echo "  note: $4 is a different build; left unpatched (not needed by PowerPC apps)"; return 3
    fi
    "$PY" "$P" apply "$1" "$2" "$3"
  }
  # .prebridge files first: they start from the pristine Snow Leopard file too
  ( cd "$PD" && find . -name '*.prebridge.rpatch' ) | while IFS= read -r p; do
    rel="${p#./}"; rel="${rel%.prebridge.rpatch}"
    rc=0; apply_patch "$ROOT/$rel" "$PD/$p" "$ROOT/$rel.prebridge" "$rel.prebridge" || rc=$?
    [ $rc = 0 ] || [ $rc = 3 ] || { echo "  FAILED $rel.prebridge"; exit 1; }
  done || failed=1
  ( cd "$PD" && find . -name '*.rpatch' ! -name '*.prebridge.rpatch' ! -name '*.alt[0-9]*.rpatch' ) | while IFS= read -r p; do
    rel="${p#./}"; rel="${rel%.rpatch}"
    rc=0; apply_patch "$ROOT/$rel" "$PD/$p" "$ROOT/$rel.new" "$rel" || rc=$?
    if [ $rc = 0 ]; then mv -f "$ROOT/$rel.new" "$ROOT/$rel"
    elif [ $rc != 3 ]; then echo "  FAILED $rel"; exit 1; fi
  done || failed=1
  [ $failed = 0 ] || die "some patches did not apply (see above): the export does not match this release"

else
  [ -d "$ROOT/System/Library" ] || die "$ROOT has no Snow Leopard files: give the export"
  setup_python
fi

say "Installing the Behistun runtime..."
# The Rosetta engine was removed (December 2026): its files go from an older install. (Mojave's i386
# libraries, the decoded translator and rhost; a copy is not kept here.)
rm -rf "$ROOT/i386" "$ROOT/rhost" "$ROOT/rhost."* "$ROOT/translate_mojave" "$ROOT/liboah_r2.dylib" "$ROOT/libr2native.dylib" \
       "$ROOT/commpage32.bin" "$ROOT/mojave_version.txt" "$ROOT/gl/libgl4es.dylib" "$ROOT/gl/libEGL.dylib" "$ROOT/gl/libGLESv2.dylib" \
       "$ROOT/native/python2.6" "$ROOT/xtype" 2>/dev/null || true
install -m 755 "$REPO/bin/rlaunch" "$ROOT/rlaunch"
# shell scripts started by PowerPC programs run with a copy of /bin/bash (copies outside /bin honour
# DYLD_INSERT_LIBRARIES) and libppcexec.dylib, so they can start PowerPC tools (src/ppcexec)
mkdir -p "$ROOT/native"
cmp -s "$REPO/bin/Behistun" "$ROOT/native/Behistun" || install -m 755 "$REPO/bin/Behistun" "$ROOT/native/Behistun"   # starts the agents; the same file in every release (src/agentstart)
install -m 755 "$REPO/bin/libppcexec.dylib" "$ROOT/native/libppcexec.dylib"
install -m 755 "$REPO/bin/hfs2hfsplus" "$ROOT/hfs2hfsplus"   # HFS (Mac OS Standard) disc images -> HFS+ (src/hfs2hfsplus)
install -m 755 "$REPO/bin/behistun-kc" "$ROOT/native/behistun-kc"   # keychain item data for PowerPC programs (src/kchelper)
install -m 755 "$REPO/bin/libjavashim.dylib" "$ROOT/native/libjavashim.dylib"   # PowerPC Java compatibility (tools/install_java.sh)
# /usr/sbin/installer started by a PowerPC installer (CS2): packages whose scripts run PowerPC tools
install -m 755 "$REPO/scripts/installer-shim" "$ROOT/native/installer-shim"
# An unsigned arm64e copy is killed at launch (SIGKILL): the arm64e part signed ad hoc (no hardened
# runtime, so DYLD_INSERT_LIBRARIES is honoured; libppcexec has an arm64e slice) runs natively.
if macho_thin arm64e /bin/bash "$ROOT/native/bash.new" && codesign -s - -f "$ROOT/native/bash.new" 2>/dev/null &&
   chmod 755 "$ROOT/native/bash.new" && [ "$("$ROOT/native/bash.new" -c 'echo ok' 2>/dev/null)" = ok ]; then
  mv -f "$ROOT/native/bash.new" "$ROOT/native/bash"
else
  rm -f "$ROOT/native/bash.new"
  echo "warning: no native bash for PowerPC programs' shell scripts (they cannot start PowerPC tools)"
fi
for f in behistun behistun-dev rjava mkwrapper.sh mkgtb.sh behistun_patch.py rsrc_icns.py helpbook.py; do install -m 755 "$REPO/scripts/$f" "$ROOT/$f"; done
# refresh the native front end of existing launchers (single-copy check, documents)
for d in /Applications/Behistun "$HOME/Applications/Behistun"; do
  for w in "$d"/*.app; do
    # (only this install's launchers: another root's, or a test install's, are not touched)
    lr=$(sed -n 's/^cd "\(.*\)"$/\1/p' "$w/Contents/MacOS/launcher.sh" 2>/dev/null | head -1)
    [ -n "$lr" ] && [ "$(cd "$lr" 2>/dev/null && pwd -P)" = "$(cd "$ROOT" && pwd -P)" ] || continue
    [ -w "$w/Contents/MacOS/launcher" ] && cp "$ROOT/rlaunch" "$w/Contents/MacOS/launcher"
    # the Rosetta engine's translate link (a copy of translate_mojave; nothing uses it now)
    rm -f "$w/Contents/MacOS/translate"
    # the camera and the microphone: macOS ends an app that uses them without saying why
    p="$w/Contents/Info.plist"; n=$(basename "$w" .app)
    [ -f "$w/Contents/MacOS/launcher.sh" ] && [ -w "$p" ] && for k in Camera:camera:video\ capture Microphone:microphone:sound\ input; do
      /usr/libexec/PlistBuddy -c "Print :NS${k%%:*}UsageDescription" "$p" >/dev/null 2>&1 ||
        /usr/libexec/PlistBuddy -c "Add :NS${k%%:*}UsageDescription string $n (a PowerPC app run by Behistun) uses the $(echo "$k" | cut -d: -f2) for $(echo "$k" | cut -d: -f3)." "$p" >/dev/null 2>&1
    done
    # the local network: without saying why, and which Bonjour services, an app's browses are refused (the Open
    # and save panels' SHARED list stayed empty)
    if [ -f "$w/Contents/MacOS/launcher.sh" ] && [ -w "$p" ] && ! /usr/libexec/PlistBuddy -c "Print :NSLocalNetworkUsageDescription" "$p" >/dev/null 2>&1; then
      /usr/libexec/PlistBuddy -c "Add :NSLocalNetworkUsageDescription string This allows the PowerPC application to find file servers and other computers on your network." "$p" >/dev/null 2>&1
      /usr/libexec/PlistBuddy -c "Delete :NSBonjourServices" "$p" >/dev/null 2>&1
      /usr/libexec/PlistBuddy -c "Add :NSBonjourServices array" "$p" >/dev/null 2>&1
      for t in _afpovertcp._tcp _smb._tcp _nfs._tcp _webdav._tcp _webdavs._tcp _ftp._tcp _rfb._tcp _adisk._tcp _odisk._tcp _device-info._tcp _ipp._tcp _printer._tcp _pdl-datastream._tcp _http._tcp; do /usr/libexec/PlistBuddy -c "Add :NSBonjourServices: string $t" "$p" >/dev/null 2>&1; done
    fi
    # Apple events to this Mac's apps (Send via Mail, AppleScript): refused with -1743, unasked, without saying why
    if [ -f "$w/Contents/MacOS/launcher.sh" ] && [ -w "$p" ] && ! /usr/libexec/PlistBuddy -c "Print :NSAppleEventsUsageDescription" "$p" >/dev/null 2>&1; then
      /usr/libexec/PlistBuddy -c "Add :NSAppleEventsUsageDescription string $n (a PowerPC app run by Behistun) works with other applications through Apple events (AppleScript, Send via Mail and the like)." "$p" >/dev/null 2>&1
    fi
  done
done 2>/dev/null || true
# Fonts in this Mac's /Library/Fonts that the root's copy lacks (suitcases an installer put there - iWork's
# Palatino, Bank Gothic, Snell Roundhand... on a Mac whose export came from an install disc): PowerPC programs
# read the root's Library/Fonts, so they never saw them. Copied in with their resource forks (the PowerPC font
# server skips symbolic links there).
for lf in "$ROOT/Library/Fonts" "$ROOT/Leopard/Library/Fonts"; do
  [ -d "$lf" ] && [ -d /Library/Fonts ] || continue
  for f in /Library/Fonts/*; do
    b=$(basename "$f"); t="$lf/$b"
    { [ -e "$t" ] || [ -L "$t" ] || [ ! -f "$f" ] || [ -L "$f" ]; } && continue
    case "$b" in
      *.ttf|*.TTF|*.otf|*.OTF|*.ttc|*.TTC|*.dfont|*.suit) ;;
      *.*) continue ;;                               # (X11's fonts.dir, fonts.list...)
      *) [ "$(stat -f %z "$f/..namedfork/rsrc" 2>/dev/null || echo 0)" -gt 0 ] || continue ;;   # a suitcase: its resource fork
    esac
    ditto "$f" "$t" 2>/dev/null || rm -f "$t"
  done
done
# current time zone rules for ICU 4.0 (CFTimeZone, NSTimeZone): Snow Leopard's icudt40b.dat has
# tzdata 2008c, and ICU prefers a loose zoneinfo.res next to it (tools/tz/build.sh)
if [ $BASE = 0 ] && [ -f "$REPO/tools/tz/zoneinfo.res" ]; then
  mkdir -p "$ROOT/usr/share/icu/icudt40b"
  install -m 644 "$REPO/tools/tz/zoneinfo.res" "$ROOT/usr/share/icu/icudt40b/zoneinfo.res"
fi
for f in bridges.spec genbridges.py bridgepatch.py; do install -m 644 "$REPO/bridges/$f" "$ROOT/$f"; done
install -m 755 "$REPO/uninstall.sh" "$ROOT/uninstall.sh"
mkdir -p "$ROOT/tools"
for f in macho.sh ppc_pkg_install.sh mpkg_install.py mdsinstall.py install_saver.py autopatch.py install_java.sh javafix.py install_versioncue.py versioncue_wake_db.py install_qtflash.sh; do
  [ -f "$REPO/tools/$f" ] && install -m 755 "$REPO/tools/$f" "$ROOT/tools/$f"
done
for f in import_java_from_media.sh fetch_java_update.sh; do   # PowerPC Java from Apple's installers
  [ -f "$REPO/import/java/$f" ] && install -m 755 "$REPO/import/java/$f" "$ROOT/tools/$f"
done
[ -f "$ROOT/xcode-manifest.txt" ] && for f in "$REPO"/bin/xcode3/*; do install -m 755 "$f" "$ROOT/usr/bin/.new" && mv -f "$ROOT/usr/bin/.new" "$ROOT/usr/bin/${f##*/}"; done   # (Xcode 3's, import_xcode.sh)
[ -d "$REPO/bin/savers" ] && { rm -rf "$ROOT/savers"; cp -R "$REPO/bin/savers" "$ROOT/savers"; }
[ -d "$ROOT/savers" ] && install -m 755 "$REPO/scripts/saverhelper.py" "$ROOT/savers/saverhelper.py"   # the screen saver agent (sandboxed savers)
[ -d "$REPO/bin/prefpanes" ] && { rm -rf "$ROOT/prefpanes"; cp -R "$REPO/bin/prefpanes" "$ROOT/prefpanes"; }
# The media browser's sources for PowerPC apps (iWork '09's Media browser, iLife '09): 10.6.8's own plug-ins are
# Intel-only, so ours (src/ilmbplugins, built on Snow Leopard) go in the root's Plug-Ins folder, which PowerPC apps
# see in place of this Mac's. They read iPhoto's and iTunes' library XML, which Behistun Media writes from Photos and
# Music (src/mediabridge; ppcx starts it: translator/src/media.c).
if [ $BASE = 0 ] && [ -d "$REPO/bin/ilmbplugins" ]; then
  ILMB="$ROOT/Library/Application Support/iLifeMediaBrowser/Plug-Ins"
  mkdir -p "$ILMB"
  rm -rf "$ILMB"/Behistun\ *.ilmbplugin
  cp -R "$REPO/bin/ilmbplugins/"*.ilmbplugin "$ILMB/"
fi
if [ -d "$REPO/bin/Behistun Media.app" ]; then
  rm -rf "$ROOT/native/Behistun Media.app"
  cp -R "$REPO/bin/Behistun Media.app" "$ROOT/native/Behistun Media.app"
fi
if [ -d "$REPO/bin/Behistun Panel.app" ]; then
  rm -rf "$ROOT/native/Behistun Panel.app"
  cp -R "$REPO/bin/Behistun Panel.app" "$ROOT/native/Behistun Panel.app"
fi
# Behistun Subsystem for Classic (Mac OS 9 programs): does nothing until its own Setup, which it opens when it is first
# used, has put Tiger's files into ROOT/Classic and a Mac OS 9 into the user's Library/Application Support/Behistun
# Subsystem for Classic (classic/README.md)
if [ -d "$REPO/bin/Behistun Subsystem for Classic.app" ]; then
  rm -rf "$ROOT/native/Behistun Subsystem for Classic.app"
  cp -R "$REPO/bin/Behistun Subsystem for Classic.app" "$ROOT/native/Behistun Subsystem for Classic.app"
fi
if [ -d "$REPO/bin/versioncue" ]; then
  mkdir -p "$ROOT/versioncue"
  for f in "$REPO/bin/versioncue"/*; do
    [ -f "$f" ] || continue
    cp "$f" "$ROOT/versioncue/$(basename "$f").new"
    mv -f "$ROOT/versioncue/$(basename "$f").new" "$ROOT/versioncue/$(basename "$f")"
  done
  install -m 755 "$REPO/scripts/versioncue" "$ROOT/versioncue/versioncue.new"
  mv -f "$ROOT/versioncue/versioncue.new" "$ROOT/versioncue/versioncue"
fi
# Behistun Preference Pane Viewer is part of Behistun Launcher now (File > Preference Panes)
rm -rf "${APPDIR:?}/Behistun Preference Pane Viewer.app"

if [ $BASE = 0 ]; then   # (what needs Snow Leopard)
say "Building the guest-toolbox overlay and bridge marks..."
( cd "$ROOT" && export PYTHON="$PY" && "$PY" genbridges.py bridges.spec >/dev/null && bash mkgtb.sh >/dev/null &&
  grep ' gtb/' bridges_patch.sh > .gtb_patch.sh && bash .gtb_patch.sh >/dev/null && rm -f .gtb_patch.sh ) ||
  die "could not build the gtb overlay"

if [ -f "$REPO/import/expected.sha1" ]; then
  say "Verifying..."
  bad=$(cd "$ROOT" && shasum -c "$REPO/import/expected.sha1" 2>&1 | grep ': FAILED' || true)
  # another accepted result (expected.alt.sha1: the patched files of the install-DVD build), or
  # an optional file left unpatched
  [ -z "$bad" ] || bad=$(echo "$bad" | while IFS= read -r l; do
    f="${l%: FAILED*}"; f="${f%: FAILED open or read}"
    grep -qxF "$f" "$REPO/import/optional_patches.txt" 2>/dev/null && continue
    ok=0
    [ -f "$REPO/import/expected.alt.sha1" ] && grep -F "  $f" "$REPO/import/expected.alt.sha1" | awk -v f="$f" 'substr($0, 43) == f' |
      while IFS= read -r a; do (cd "$ROOT" && echo "$a" | shasum -c -s) && echo ok; done | grep -q ok && ok=1
    [ $ok = 1 ] || echo "$l"
  done || true)
  if [ -n "$bad" ]; then
    echo "$bad"
    # An update doesn't touch Snow Leopard's own files: one that differs did so before, and stopping here left
    # the permissions and the agents undone as well.
    [ $UPDATE = 1 ] || die "verification failed: the files above differ from this release"
    echo "WARNING: the files above differ from this release. If PowerPC apps don't work, run Behistun Setup again with the Snow Leopard files."
  fi
fi
fi

# The list of CSSM's modules, which securityd made when 10.6 and 10.5 started (tools/mdsinstall.py). Without it
# no program can use CSSM's encryption (Office 2008's Setup Assistant, ExtendScript Toolkit CS4). Needs root.
mds_list() {   # ROOT FOLDER [VAR=VALUE]
  [ "$(id -u)" = 0 ] && [ -d "$1/System/Library/Frameworks/Security.framework" ] && [ ! -f "$1/$2/mdsDirectory.db" ] || return 0
  mkdir -p "$1/$2" && env HOME=/var/root $3 "$ROOT/rpython" "$ROOT/tools/mdsinstall.py" >/dev/null 2>&1 ||
    say "The list of encryption modules was not made: $ROOT/tools/mdsinstall.py"
}
mds_list "$ROOT" private/var/db/mds/system
mds_list "$ROOT/Leopard" private/var/tmp/mds/system BEHISTUN_PY25=1

if [ $SYSTEM = 1 ]; then
  # shared install: owned by root, writable by administrators (patching apps, making launchers),
  # readable and runnable by everyone
  say "Setting permissions for all users..."
  mkdir -p "$ROOT/apps"
  # (a locked file, or one a helper removes meanwhile, is named in the log; it doesn't fail the install)
  chflags -R nouchg "$ROOT" 2>/dev/null || true
  chown -R root:admin "$ROOT" || say "The owner of some files could not be set (see above)."
  chmod -R u+rwX,g+rwX,o+rX,o-w "$ROOT" || say "The permissions of some files could not be set (see above)."
  if [ -d /Applications/Behistun ]; then
    chown -R root:admin /Applications/Behistun || say "The owner of some launchers could not be set (see above)."
    chmod -R u+rwX,g+rwX,o+rX,o-w /Applications/Behistun || say "The permissions of some launchers could not be set (see above)."
  fi
fi
# Behistun Setup ran Snow Leopard's Python as root with the user's HOME, and ppcx made its wrapper bundle there:
# root then owned ~/Library/Caches/ppcx, and the user's apps could not get theirs (crossed-out Dock tiles).
# Give it back. (ppcx no longer makes wrappers as root.)
if [ "$(id -u)" = 0 ]; then
  cu=$(console_user)
  if [ -n "$cu" ] && [ "$cu" != root ]; then
    ch=$(dscl . -read "/Users/$cu" NFSHomeDirectory 2>/dev/null | awk '{print $2}')
    if [ -n "$ch" ] && [ -d "$ch/Library/Caches/ppcx" ] && [ "$(stat -f %u "$ch/Library/Caches/ppcx")" = 0 ]; then
      chown -R "$cu" "$ch/Library/Caches/ppcx" && say "Gave $ch/Library/Caches/ppcx back to $cu."
    fi
  fi
fi
restart_agent() {   # JOB PLIST: 1 when it isn't loaded. Started again if it runs or starts at login
  local st; st=$(launchctl print "$1" 2>/dev/null) || return 1
  if grep -q RunAtLoad "$2" || echo "$st" | grep -q '^[[:space:]]*pid = '; then launchctl kickstart -k "$1" >/dev/null 2>&1 || true; fi
}
if [ $AGENTS = 1 ]; then
  say "Installing the helper agents (started on demand, exit when no PowerPC app runs)..."
  mkdir -p "$AGENTDIR"
  for t in "$REPO"/agents/*.plist; do
    a="$AGENTDIR/$(basename "$t")"
    sed -e "s#__ROOT__#$ROOT#g" "$t" > "$a.new"
    # an agent whose program the root does not have (distnoted: in the import list since Dec 8, absent from
    # roots imported before): not installed, and an installed copy removed. Loaded, launchd started it in a
    # loop (exit 66) while holding its name, CoreFoundation's distributed-notification client got error 1100
    # and trapped, so the translated fontd died at start and every PowerPC app waited for fonts.
    # (the program itself, not what runs it. Classic's agents are installed without Classic, too: Classic Setup
    # runs without a password and can't add them later, and Classic never finished starting without them)
    prog=$(sed -n "s#.*<string>\($ROOT/[^<]*\)</string>.*#\1#p" "$a.new" | grep -vE "/(behistun|Behistun|ppcx|Classic|Leopard)\$" | tail -1)
    case "$t" in *com.behistun.classic.*) prog=;; esac
    if [ -n "$prog" ] && [ ! -e "$prog" ]; then
      rm -f "$a.new"
      if [ -e "$a" ]; then
        if [ $SYSTEM = 1 ]; then
          u=$(console_user); uid=$(id -u "$u" 2>/dev/null || echo)
          [ -n "$uid" ] && [ "$uid" != 0 ] && launchctl bootout "gui/$uid/$(basename "$t" .plist)" 2>/dev/null || true   # (not loaded: fine)
        else
          launchctl unload "$a" 2>/dev/null || true
        fi
        rm -f "$a"
      fi
      case "$BASE:$t" in 0:*com.behistun.ppc.*) say "Not installing $(basename "$t" .plist): $prog is not in this Snow Leopard import (import it again with Behistun Setup).";; esac      # (another subsystem's: that one is not installed)
      continue
    fi
    # An agent that has not changed keeps its file and stays loaded; it is only restarted, for the new translator.
    # macOS takes a replaced file or program for a new background item, and said "can run in the background" for
    # every agent again at each update, at the login after it and whenever another subsystem was added
    # (native/Behistun, which starts them, is the same in every release for that reason: src/agentstart).
    l=$(basename "$t" .plist); chmod 644 "$a.new"
    [ $SYSTEM = 1 ] && chown root:wheel "$a.new"
    same=0
    if cmp -s "$a.new" "$a" && [ "$(stat -f %u:%Lp "$a")" = "$(stat -f %u:%Lp "$a.new")" ]; then same=1; rm -f "$a.new"; fi
    if [ $SYSTEM = 1 ]; then
      # replace any per-user copy of the agent for the person logged in now, then load the shared one
      u=$(console_user); uid=$(id -u "$u" 2>/dev/null || echo); h=""
      if [ -n "$uid" ] && [ "$uid" != 0 ]; then
        h=$(dscl . -read "/Users/$u" NFSHomeDirectory 2>/dev/null | awk '{print $2}')
        if [ $same = 1 ] && [ ! -e "$h/Library/LaunchAgents/$l.plist" ] && restart_agent "gui/$uid/$l" "$a"; then continue; fi
        launchctl bootout "gui/$uid/$l" 2>/dev/null || true
        # bootout returns before a running job has ended; bootstrapping it again then fails
        # (the translated fontd was left unloaded after an upgrade: no font server for PowerPC apps)
        for i in $(seq 1 100); do launchctl print "gui/$uid/$l" >/dev/null 2>&1 || break; sleep 0.1; done
        [ -n "$h" ] && rm -f "$h/Library/LaunchAgents/$l.plist"
      fi
      [ $same = 1 ] || mv -f "$a.new" "$a"
      if [ -n "$uid" ] && [ "$uid" != 0 ]; then
        for i in 1 2 3 4 5 6 7 8 9 10; do
          # (|| true: set -e ended the whole install here, and the installer package with it, when an agent was
          # still stopping or the person had turned Behistun off in System Settings > Login Items)
          launchctl bootstrap "gui/$uid" "$a" 2>/dev/null || true
          launchctl print "gui/$uid/$l" >/dev/null 2>&1 && break
          sleep 0.5
        done
        launchctl print "gui/$uid/$l" >/dev/null 2>&1 || say "Could not load $l; it is loaded at the next login (if Behistun is allowed in System Settings > General > Login Items)."
      fi
    else
      if [ $same = 1 ] && restart_agent "gui/$(id -u)/$l" "$a"; then continue; fi
      launchctl unload "$a" 2>/dev/null || true
      [ $same = 1 ] || mv -f "$a.new" "$a"
      launchctl load "$a" || true
    fi
  done
fi
# The translated spell server (AppleSpell.service, which ppcx starts when an app first checks spelling - not a
# launchd agent) went on running the old translator after an update: a deadlock fixed in the new one (Dec 7, the
# work queue) stayed, and spelling did nothing until the person logged out. It is stopped for the person logged
# in now; the next spelling check starts the new one. BEHISTUN_KEEP_SPELL=1: left running.
if [ -z "$BEHISTUN_KEEP_SPELL" ]; then
  if [ "$(id -u)" = 0 ]; then su_=$(console_user); su_id=$(id -u "$su_" 2>/dev/null || echo); else su_id=$(id -u); fi
  if [ -n "$su_id" ] && [ "$su_id" != 0 ] &&
     pkill -U "$su_id" -f "^$ROOT/ppcx $ROOT/System/Library/Services/AppleSpell.service/" 2>/dev/null; then
    say "Stopped the running PowerPC spell server; it starts again when needed."
  fi
fi
if [ $APPS = 1 ] && [ -d "$REPO/bin/Behistun Launcher.app" ]; then
  say "Installing Behistun Launcher.app into $APPDIR..."
  mkdir -p "$APPDIR"
  rm -rf "$APPDIR/Behistun Launcher.app"
  cp -R "$REPO/bin/Behistun Launcher.app" "$APPDIR/"
  /usr/libexec/PlistBuddy -c "Delete :BehistunRoot" "$APPDIR/Behistun Launcher.app/Contents/Info.plist" 2>/dev/null || true
  /usr/libexec/PlistBuddy -c "Add :BehistunRoot string $ROOT" "$APPDIR/Behistun Launcher.app/Contents/Info.plist"
  codesign -f -s - "$APPDIR/Behistun Launcher.app" 2>/dev/null || true
fi
# Version Cue is optional and uses Adobe's existing installation plus the PPC Java export.
if [ "$SYSTEM" = 1 ] && [ "$AGENTS" = 1 ] && [ "$(id -u)" = 0 ] &&
   [ -f /Library/Preferences/com.adobe.versioncueCS2.plist ] &&
   [ -f "$ROOT/System/Library/Frameworks/JavaVM.framework/Versions/1.5.0/Libraries/libclient.dylib" ] &&
   [ -x "$ROOT/versioncue/controller" ]; then
  "$PY" "$ROOT/tools/install_versioncue.py" --root "$ROOT" ||
    say "Version Cue setup did not complete; run tools/install_versioncue.py for diagnostics."
fi
# Framework links the manifest does not carry (Versions/Current, Resources, the binary): without them
# 10.6's CFBundle made no bundle of Quartz's QuickLookUI, and Open dialog previews said "Can't load
# Display Bundles" (tools/fix_fwlinks.sh)
[ $BASE = 0 ] && [ -f "$REPO/tools/fix_fwlinks.sh" ] && bash "$REPO/tools/fix_fwlinks.sh" "$ROOT" | tail -1
# An export from a source without iWork '09 (an install DVD) carried its manifest links only: a folder of
# dangling links that hid the real iWork installed later (export_from_sl.py no longer makes them).
IW="$ROOT/Library/Application Support/iWork '09"
if [ -d "$IW" ] && [ -z "$(find "$IW" -type f -print -quit)" ]; then rm -rf "$IW"; say "Removed an empty iWork '09 folder (links only) from the Snow Leopard files"; fi
say "Done."
[ $BASE = 1 ] && { [ -d "$ROOT/Leopard/System" ] || [ -d "$ROOT/Classic/System" ] || echo "Choose the subsystem to install:   open \"$APPDIR/Behistun Launcher.app\""; exit 0; }
echo "Run a PowerPC app:   open \"$APPDIR/Behistun Launcher.app\"   (or: $ROOT/behistun /path/App.app)"
echo "Command-line tools:  $ROOT/behistun /path/to/tool ARGS"
echo "Patch an app so a double-click just works:   $ROOT/rpython $ROOT/behistun_patch.py /path/App.app"
