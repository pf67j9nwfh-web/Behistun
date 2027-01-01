#!/bin/bash
# import_xcode.sh MEDIA [ROOT]
#   Installs Apple's Xcode 3 developer tools (3.0 to 3.1.4: the .dmg, or its mounted disc or folder) for a Mac OS X
#   subsystem: every package of the disc, inside ROOT (/Library/Behistun/Leopard, the 64-bit one, unless given;
#   /Library/Behistun: the 32-bit one).
#
#   Apple's own installer would write to /Developer, /usr/bin, /usr/include and /System/Library of this Mac. Nothing goes
#   there: ROOT/Developer, ROOT/usr and ROOT/System are what PowerPC programs of the subsystem see under those names, and
#   macOS and today's Xcode never look in them. A file that ROOT has already is kept, except a library without PowerPC
#   code that the disc has with it (Snow Leopard's for Shark, Saturn and so on are for Intel only). Left out: the kernel extensions
#   of the CHUD tools (no use without that kernel). Removal: import_xcode.sh --remove [ROOT].
set -u
REMOVE=; [ "${1:-}" = --remove ] && { REMOVE=1; shift; set -- - "$@"; }
HERE=$(cd "$(dirname "$0")" && pwd); MEDIA=${1:-}; ROOT=${2:-/Library/Behistun/Leopard}; LIST=xcode-manifest.txt
die() { echo "import_xcode: $*" >&2; exit 1; }
clean() { [ -e "$1" ] || return 0; chmod -R u+w "$1" 2>/dev/null; rm -rf "$1"; }     # (some of the packages' folders are read-only)
[ -n "$MEDIA" ] || { sed -n '2,12s/^# \{0,1\}//p' "$0"; exit 64; }
SL=; [ -x "$ROOT/ppcx64" ] || { [ -x "$ROOT/ppcx" ] && [ -d "$ROOT/System/Library/Frameworks/Carbon.framework" ] && SL=1; } || die "$ROOT is not a Mac OS X subsystem"
[ -w "$ROOT" ] || die "$ROOT cannot be written: run this with sudo"
cd "$ROOT" || exit 1; ROOT=$PWD
if [ -n "$REMOVE" ]; then
    [ -f $LIST ] || die "no Xcode installed in $ROOT"
    # (files and links first, then the folders that are empty; the list holds only what this script added)
    grep '/$' $LIST | tr '\n' '\0' | xargs -0 chmod u+w 2>/dev/null
    grep -v '/$' $LIST | tr '\n' '\0' | xargs -0 rm -f
    clean ./Developer
    grep '/$' $LIST | sort -r | while IFS= read -r f; do rmdir "./$f" 2>/dev/null; done
    rm -f $LIST; echo "Xcode removed from $ROOT"; exit 0
fi

if [ -n "$SL" ]; then T3=$HERE/../../bin/xcode3; [ -x "$T3/lipo" ] || die "no $T3/lipo"      # (tools Xcode expects of the system: src/xcode3)
else for t in lipo arch ruby; do [ -e "usr/bin/$t" ] || die "these Leopard files are missing $t: reinstall Leopard with this version of Behistun Setup, then install Xcode"; done; fi
TMP=$(mktemp -d "${TMPDIR:-/tmp}/xcode3.XXXXXX") || exit 1; MNT=
trap '[ -n "$MNT" ] && hdiutil detach "$MNT" -quiet; clean "$TMP"' EXIT
case "$MEDIA" in /*) ;; *) MEDIA=$OLDPWD/$MEDIA;; esac
if [ -f "$MEDIA" ]; then
    mkdir "$TMP/mnt"
    if hdiutil attach -readonly -nobrowse -noautoopen -mountpoint "$TMP/mnt" "$MEDIA" >/dev/null 2>&1 </dev/null; then MNT=$TMP/mnt; MEDIA=$MNT
    else    # (open already, in the Finder: that disc, which stays open)
        d=$(hdiutil info 2>/dev/null | awk -v m="$MEDIA" '/^image-path/ { sub(/^[^:]*: /, ""); on = $0 == m } on && /^\/dev\// && match($0, /\t\/[^\t]*$/) { print substr($0, RSTART + 1); exit }')
        [ -d "$d" ] || die "cannot open $MEDIA"; MEDIA=$d
    fi
fi
P=
for d in "$MEDIA" "$MEDIA/Packages" "$MEDIA/Optional Installs/Xcode Tools/Packages" "$MEDIA/Xcode Tools/Packages"; do [ -f "$d/DeveloperTools.pkg" ] && { P=$d; break; }; done
[ -n "$P" ] || die "no Xcode 3 packages found (DeveloperTools.pkg)"
[ -f "$P/gcc4.0.pkg" ] || die "this Xcode is not version 3.0 or 3.1"
[ "$(df -k "$ROOT" | awk 'END{print $4}')" -gt 6000000 ] || die "not enough free space (6 GB)"

# where the packages go, from the disc's own XcodeTools.mpkg: to /Developer, to /, or both
DEV="DeveloperTools DeveloperToolsCLI gcc4.0 gcc4.2 llvm-gcc4.2 MacOSX10.3.9 MacOSX10.4.Universal MacOSX10.5 OpenGLApps DevExamples DevDocumentation OtherDevDocumentation DevToolsDocumentation X11Documentation gcc3.3ADCDocs gcc4.0ADCDocs gcc4.2ADCDocs"
SYS="DevSDK DeveloperToolsCLI gcc4.0 gcc4.2 gcc3.3 X11SDK QuickTimeSDK OpenGLSDK WebKitSDK FireWireSDK BluetoothSDK CoreAudioSDK JavaSDK X11Documentation Xcode3.xExtras DeveloperToolsSystemSupport VersionedDeveloperToolsSystemSupport DistributedBuildsSupport CHUD WebObjectsRuntime WebObjectsDevelopment WebObjectsDocumentation WebObjectsExamples"
ppc() { [ -f "$1" ] && file -b - < "$1" | grep -q ppc; }
put() {     # put PACKAGE FOLDER: its files into ROOT/FOLDER, those already there kept
    local d=$TMP/pkg pay
    [ -f "$P/$1.pkg" ] || return 0
    echo "  $1"; clean "$d"
    pkgutil --expand "$P/$1.pkg" "$d" || { echo "import_xcode: $1.pkg cannot be read" >&2; return 1; }
    pay=$(find "$d" -name Payload -type f | head -1); [ -n "$pay" ] || return 0
    mkdir -p "$ROOT/$2"; clean "$TMP/files"
    ditto -x -z "$pay" "$TMP/files" || { echo "import_xcode: $1.pkg: damaged" >&2; return 1; }
    rm -rf "$TMP/files/System/Library/Extensions"
    [ -n "$2" ] || (cd "$TMP/files" && ls -d System/Library/PrivateFrameworks/*.framework usr/lib/*.dylib 2>/dev/null) | while IFS= read -r f; do
        t=$f; case "$f" in *.framework) t=${f##*/}; t=$f/${t%.framework};; esac
        [ -f "$ROOT/$t" ] && ppc "$TMP/files/$t" && ! ppc "$ROOT/$t" && clean "$ROOT/$f"; done
    # (a folder of the package where the subsystem has a file, such as a newer version's interface file: rsync would replace it)
    (cd "$TMP/files" && find . -mindepth 1 -type d -print0) | while IFS= read -r -d '' f; do
        t="$ROOT/$2/$f"; { [ -e "$t" ] || [ -L "$t" ]; } && [ ! -d "$t" ] && clean "$TMP/files/$f"; done
    (cd "$TMP/files" && find . -mindepth 1 \( -type d -exec printf '%s/\n' {} \; -o -print \)) | sed 's#^\./##' | while IFS= read -r f; do
        t="${2:+$2/}$f"; [ -e "$ROOT/${t%/}" ] || [ -L "$ROOT/${t%/}" ] || printf '%s\n' "$t"; done > "$TMP/new"
    grep -v '^Developer/' "$TMP/new" >> "$ROOT/$LIST"
    chmod -R u+rwX "$TMP/files" 2>/dev/null || true
    rsync -aK --ignore-existing "$TMP/files/" "$ROOT/$2/" || return 1
}
touch $LIST; bad=
echo "Developer tools:"; for p in $DEV; do put $p Developer || bad="$bad $p"; done
echo "System headers, compilers, and tools:"; for p in $SYS; do put $p "" || bad="$bad $p"; done
[ -z "$SL" ] || for t in "$T3"/*; do t=${t##*/}; [ -e "usr/bin/$t" ] || { install -m 755 "$T3/$t" "usr/bin/$t" && echo "usr/bin/$t" >> $LIST; }; done
# the installer's own last steps that matter here
[ -d usr/share/xcode-select ] || { mkdir -p usr/share/xcode-select; printf 'usr/share/xcode-select/\nusr/share/xcode-select/xcode_dir_path\n' >> $LIST; }; printf /Developer > usr/share/xcode-select/xcode_dir_path
# Leopard's Java commands (javac, jar...) and ant, which the Java project templates and examples start from /usr/bin
link() { [ -e "$2" ] || [ -L "$2" ] || { ln -s "$1" "$2" && echo "$2" >> $LIST; }; }
J=System/Library/Frameworks/JavaVM.framework; [ -d $J/Commands/ ] || J=$J/Versions/CurrentJDK
if [ -d $J/Commands/ ]; then
    for p in $J/Commands/*; do link "../../$J/Commands/${p##*/}" "usr/bin/${p##*/}"; done
    for p in usr/share/java/ant-*/; do [ -d "$p" ] && { p=${p%/}; link "${p##*/}" usr/share/java/ant; link ../share/java/ant/bin/ant usr/bin/ant; mkdir -p Developer/Java; link ../../usr/share/java/ant Developer/Java/Ant; break; }; done
fi
sort -u $LIST -o $LIST; chmod 644 $LIST
[ "$(id -u)" = 0 ] && chown -R root:admin Developer
[ -z "$bad" ] || die "not installed:$bad"
V=$(/usr/libexec/PlistBuddy -c "Print CFBundleShortVersionString" Developer/Applications/Xcode.app/Contents/version.plist 2>/dev/null)
echo "Xcode ${V:-3} installed: $ROOT/Developer/Applications/Xcode.app"
