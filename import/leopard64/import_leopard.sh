#!/bin/bash
# import_leopard.sh - put Mac OS X 10.5.8 Leopard's files into the folder "Leopard" of a Behistun install, for the
# Behistun Subsystem for 64-bit Mac OS X PowerPC: from a Leopard install DVD (the disc, or an .iso/.dmg image of it)
# and Apple's updates. Behistun Setup runs it; it needs no Command Line Tools and nothing of the other subsystems.
#
#   import_leopard.sh --dvd DISC --updates DIR --root BEHISTUN-ROOT [--work DIR]
#   import_leopard.sh --root BEHISTUN-ROOT --remove
#
#   --dvd DISC     or Behistun-Leopard-export.tar.gz, made on a Leopard Mac by the Leopard Export Kit (import/leopard)
#   --updates DIR  a folder holding Apple's updates (the files listed in updates.tsv)
#   --work DIR     where the disc is unpacked (about 6 GB, removed at the end; default a folder next to Leopard's files)
#
# Only what programs load is kept, thinned to its 32-bit and 64-bit PowerPC parts. An earlier import is replaced once
# the new one is complete. Progress lines start with "==> " (Behistun Setup shows them).
set -o pipefail
export PATH=/usr/bin:/bin:/usr/sbin:/sbin
HERE="$(cd "$(dirname "$0")" && pwd)"
DVD=; UPD=; ROOT=; WORK=; REMOVE=0
while [ $# -gt 0 ]; do
  case "$1" in
    --dvd) DVD="$2"; shift 2;;
    --updates) UPD="$2"; shift 2;;
    --root) ROOT="$2"; shift 2;;
    --work) WORK="$2"; shift 2;;
    --remove) REMOVE=1; shift;;
    -h|--help) sed -n '2,15p' "$0" | sed 's/^# \{0,1\}//'; exit 0;;
    *) echo "error: unknown option $1"; exit 1;;
  esac
done
say() { echo "==> $*"; }
fail() { echo "error: $*"; exit 1; }
[ -n "$ROOT" ] && [ -x "$ROOT/native/ppcx64" ] || fail "Behistun is not installed in ${ROOT:-(no --root given)}"
L="$ROOT/Leopard"
if [ $REMOVE = 1 ]; then rm -rf "$L"; echo "Leopard's files are removed."; exit 0; fi
[ -n "$DVD" ] || fail "no Leopard install disc given (--dvd)"
[ -n "$UPD" ] && [ -d "$UPD" ] || fail "no folder of Leopard updates given (--updates)"
UPD="$(cd "$UPD" && pwd -P)"
LIST="$HERE/updates.tsv"

say "Checking the Leopard updates"
missing=0
while IFS=$'\t' read -r name size url; do
  case "$name" in ''|'#'*) continue;; esac
  # (-L: Setup hands over the updates as symlinks)
  [ "$(stat -L -f %z "$UPD/$name" 2>/dev/null)" = "$size" ] || { echo "   missing or incomplete: $name"; missing=1; }
done < "$LIST"
[ $missing = 0 ] || fail "some Leopard updates are missing or incomplete (listed above)"

N="$ROOT/Leopard.new"; WORK="${WORK:-$ROOT/Leopard.work}"
rm -rf "$N" "$WORK"; mkdir -p "$N" "$WORK" || fail "$ROOT can't be written to"
WORK="$(cd "$WORK" && pwd -P)"; ATTACHED=
cleanup() { [ -n "$ATTACHED" ] && hdiutil detach -quiet "$ATTACHED" 2>/dev/null; chmod -R u+rwX "$WORK" "$N" 2>/dev/null; rm -rf "$WORK" "$N"; }
trap cleanup EXIT
avail=$(df -k "$WORK" | awk 'NR==2 {print $4}')
[ "${avail:-0}" -ge 10000000 ] || fail "about 10 GB of free space is needed in $WORK"

MNT=; PK=; EXPORT=
sv() { /usr/libexec/PlistBuddy -c "Print :$1" "$2/System/Library/CoreServices/SystemVersion.plist" 2>/dev/null; }
case "$DVD" in *.tar.gz|*.tgz) EXPORT="$DVD";; *) say "Opening the Leopard install disc";; esac
if [ -n "$EXPORT" ]; then
  say "Unpacking the export from a Leopard Mac"
  [ -f "$EXPORT" ] || fail "$EXPORT not found"
  mkdir "$WORK/x" "$WORK/x/root" && tar xzof "$EXPORT" -C "$WORK/x/root" 2> "$WORK/tar.err" || fail "$(basename "$EXPORT") could not be unpacked: $(tail -1 "$WORK/tar.err")"
  [ -f "$WORK/x/root/leopard_version.txt" ] || fail "$(basename "$EXPORT") was not made by the Leopard Export Kit"
  chmod -RN "$WORK/x/root"; chmod -R u+rwX "$WORK/x/root"
  rm "$WORK/x/root/leopard_version.txt"; MNT="$WORK/x/root"
elif [ -d "$DVD" ]; then MNT="$(cd "$DVD" && pwd -P)"
else
  [ -f "$DVD" ] || fail "$DVD not found"
  hdiutil attach -nobrowse -readonly -noverify -mountrandom /tmp -plist "$DVD" > "$WORK/attach.plist" 2> "$WORK/attach.err" ||
    fail "$(basename "$DVD") could not be opened: $(tail -1 "$WORK/attach.err")"
  i=0
  while /usr/libexec/PlistBuddy -c "Print :system-entities:$i" "$WORK/attach.plist" >/dev/null 2>&1; do
    m=$(/usr/libexec/PlistBuddy -c "Print :system-entities:$i:mount-point" "$WORK/attach.plist" 2>/dev/null)
    d=$(/usr/libexec/PlistBuddy -c "Print :system-entities:$i:dev-entry" "$WORK/attach.plist" 2>/dev/null)
    [ -n "$ATTACHED" ] || ATTACHED="${d%s[0-9]*}"
    [ -n "$m" ] && [ -d "$m/System/Installation/Packages" ] && MNT="$m"
    i=$((i + 1))
  done
fi
[ -n "$EXPORT" ] || PK="$MNT/System/Installation/Packages"
[ -n "$EXPORT" ] || { [ -n "$MNT" ] && [ -d "$PK" ]; } || fail "$(basename "$DVD") is not a Mac OS X install disc"
V=$(sv ProductVersion "$MNT")
case "$V" in 10.5*) ;; *) fail "$(basename "$DVD") is not a Mac OS X 10.5 Leopard install disc or export${V:+ (it is $V)}";; esac
[ -n "$EXPORT" ] || [ -f "$PK/Essentials.pkg" ] || fail "the disc has no Essentials package (an Apple restore disc for one Mac model?)"
echo "   Mac OS X $V ($(sv ProductBuildVersion "$MNT"))"

# the disc's packages with libraries, fonts, sounds and the like (missing ones are skipped), then the updates
DVD_PKGS="BaseSystem Essentials BSD AdditionalEssentials AdditionalFonts AdditionalSpeechVoices AsianLanguagesSupport X11User
Java MediaFiles Safari Mail iCal iChat AddressBook Automator DVDPlayer iTunes iPodSupport OxfordDictionaries PodcastCapture
BrazilianPortuguese Danish Dutch Finnish French German Italian Japanese Korean Norwegian Polish Portuguese Russian
SimplifiedChinese Spanish Swedish TraditionalChinese"
packages() {
  [ -n "$EXPORT" ] || for p in $DVD_PKGS; do [ -f "$PK/$p.pkg" ] && echo "$PK/$p.pkg"; done
  while IFS=$'\t' read -r name size url; do case "$name" in ''|'#'*) ;; *) echo "$UPD/$name";; esac; done < "$LIST"
}
TOOLS="arch iconv lipo strings c++filt codesign codesign_allocate gnutar makeinfo texi2html install-info mklocale colldef compile_et swig apr-1-config apu-1-config wx-config
ruby irb erb ri rdoc gem testrb rake python python2.5 python-config python2.5-config pythonw pythonw2.5 tclsh tclsh8.4 wish wish8.4 osacompile"
# into a folder of its own first: its ._ files (Finder info, resource forks) belong to its own files (import/dvd)
unpack() {     # package, folder
  mkdir -p "$2/root" && cd "$2" || return 1
  case "$1" in
    *.tar)     # an older update: NAME.tar holds NAME.pkg.tar, that a package folder with an Archive.pax.gz
      tar -xf "$1" && tar -xf ./*.pkg.tar && mv ./*.pkg/Contents/Archive.pax.gz Payload;;
    *) xar -xf "$1" Payload;;
  esac 2>/dev/null || { echo "error: $(basename "$1") could not be opened"; return 1; }
  # Leopard's parts for the kernel, its commands and programs are not needed, but for those that build scripts and Xcode 3 (import_xcode.sh) expect
  (cd root && gunzip -c ../Payload | cpio -idm --quiet './System/Library/*' './Library/*' './usr/*') 2>>"$WORK/cpio.log"
  rm -f Payload; chmod -R u+rwX root; dot_clean -m root 2>/dev/null
  mkdir root/usr/keep 2>/dev/null; for i in $TOOLS; do [ -e "root/usr/bin/$i" ] || [ -L "root/usr/bin/$i" ] && mv "root/usr/bin/$i" root/usr/keep/; done
  rm -rf root/usr/bin; [ -d root/usr/keep ] && { rmdir root/usr/keep 2>/dev/null || mv root/usr/keep root/usr/bin; }
  rm -rf root/usr/share/{man,doc,info,vim,groff,emacs,httpd,examples,file,enscript,texinfo,uucp,snmp,cracklib,dict} root/usr/include root/usr/standalone \
    "root/System/Library/User Template" root/System/Library/Caches root/Library/Caches root/Library/Receipts "root/Library/User Pictures" "root/Library/Desktop Pictures" root/Library/Documentation root/Library/WebServer
  # this Mac's own services are offered instead (its Services menu); of Leopard's, only the spelling server is used
  find root/System/Library/Services -mindepth 1 -maxdepth 1 ! -name AppleSpell.service -exec rm -rf {} + 2>/dev/null
  return 0
}
merge() {      # folder
  # what an update has as a file or link where the disc had a folder (JavaPluginCocoa.bundle), ditto can't replace
  (cd "$1/root" && find . \( -type l -o -type f \) -print0) | while IFS= read -r -d '' f; do
    [ -d "$N/$f" ] && [ ! -L "$N/$f" ] && rm -rf "${N:?}/$f"; done
  ditto --arch ppc --arch ppc64 "$1/root" "$N" 2>>"$WORK/ditto.log" || { tail -3 "$WORK/ditto.log"; return 1; }
}

[ -n "$EXPORT" ] && what="the updates" || what="Leopard from the disc and the updates"
say "Unpacking $what (5–15 minutes)"
if [ -n "$EXPORT" ]; then merge "$WORK/x" || fail "the export's files could not be copied"; fi
packages > "$WORK/list"; total=$(wc -l < "$WORK/list"); n=0
while IFS= read -r p; do
  n=$((n + 1)); rm -rf "$WORK/x"
  (unpack "$p" "$WORK/x") && merge "$WORK/x" || fail "$(basename "$p") could not be unpacked"
  echo "   $(basename "$p") ($n of $((total)))"
done < "$WORK/list"
rm -rf "$WORK/x"

say "Keeping the Leopard files Behistun needs"
# usr: the libraries and what they read; of its programs only the two servers that run as helpers, and cups' and Rosetta's parts
mkdir "$N/usr/sbin.keep" "$N/usr/libexec.keep"
mv "$N/usr/sbin/distnoted" "$N/usr/sbin/pboard" "$N/usr/sbin.keep/" || fail "Leopard's servers are missing from the disc"
for d in cups oah; do [ -e "$N/usr/libexec/$d" ] && mv "$N/usr/libexec/$d" "$N/usr/libexec.keep/"; done
rm -rf "$N/usr/sbin" "$N/usr/libexec"; mv "$N/usr/sbin.keep" "$N/usr/sbin"; mv "$N/usr/libexec.keep" "$N/usr/libexec"
# System/Library and Library: not what only Mac OS X itself used (the other Mac OS X subsystem has none of it either);
# Library/Widgets stays, for Behistun Panel, and Library/Dictionaries for its Dictionary widget; System/Library/SystemProfiler
# for Leopard's System Profiler, which opens no window with this Mac's own report plug-ins
(cd "$N/System/Library" && rm -rf PreferencePanes "Input Methods" "Screen Savers" Automator Perl LoginPlugins StartupItems LaunchDaemons LaunchAgents \
  ScreenReader DirectoryServices)
(cd "$N/Library" && rm -rf "Internet Plug-Ins" "Screen Savers" PreferencePanes StartupItems LaunchDaemons LaunchAgents Perl Python WebServer)
# (programs see this Mac's own /Library/QuickTime: Apple's component goes where Snow Leopard has its ProRes decoder)
mv "$N/Library/QuickTime/AppleProRes422.component" "$N/System/Library/QuickTime/" || fail "the ProRes component is missing from the updates"
for a in "$N/System/Library/CoreServices"/*.app; do case "$a" in */Finder.app|*/Installer.app) ;; *) rm -rf "$a";; esac; done
# System/Library/Extensions: only those with plug-ins that programs load (IOKit's user clients)
for k in "$N/System/Library/Extensions"/*; do
  case "$(basename "$k")" in
    AppleUSBMultitouch.kext|IOFireWireAVC.kext|IOFireWireFamily.kext|IOFireWireSBP2.kext|IOHIDFamily.kext|IOSCSIArchitectureModelFamily.kext|IOStreamFamily.kext|IOUSBFamily.kext|IOVideoFamily.kext|ImmersionForceFeedback.kext|LogitechForceFeedback.kext) ;;
    *) rm -rf "$k";;
  esac
done
for i in System/Library/Frameworks/Carbon.framework/Carbon System/Library/Frameworks/Cocoa.framework/Cocoa usr/lib/libSystem.B.dylib usr/lib/dyld System/Library/CoreServices/SystemVersion.plist; do
  [ -e "$N/$i" ] || fail "$i is missing from the unpacked files"; done
file "$N/usr/lib/libSystem.B.dylib" | grep -q ppc64 || fail "the disc's files have no 64-bit PowerPC parts"
V=$(sv ProductVersion "$N"); [ "$V" = 10.5.8 ] || fail "the unpacked files are Mac OS X $V, not 10.5.8"
# (CarbonLib's resource fork says that it is a library: AppleWorks and other CFM apps quit without it. Many fonts are nothing but theirs;
# one is looked at, too: CarbonLib can come from an update.)
for f in "System/Library/CFMSupport/CarbonLib" "System/Library/Fonts/Times LT MM"; do
  [ ! -f "$N/$f" ] || [ -s "$N/$f/..namedfork/rsrc" ] ||
    fail "the files in this copy of Leopard have lost their resource forks. Choose the original disc image, or make a new export with the Leopard Export Kit."
done
chmod -R u+rwX,go+rX,go-w "$N"
for l in gl native ppcx behistun; do ln -s "../$l" "$N/$l"; done      # Behistun's own parts, shared by its subsystems
ln -s ../native/ppcx64 "$N/ppcx64"
printf 'Mac OS X %s (%s), from %s\n' "$V" "$(sv ProductBuildVersion "$N")" "$(basename "$DVD")" > "$N/leopard-version.txt"
if [ -e "$L" ]; then mv "$L" "$ROOT/Leopard.old" || fail "the installed Leopard files can't be replaced"; fi
mv "$N" "$L" || { mv "$ROOT/Leopard.old" "$L" 2>/dev/null; fail "Leopard's files could not be put in place"; }
rm -rf "$ROOT/Leopard.old"
say "Leopard files ready: $L"
