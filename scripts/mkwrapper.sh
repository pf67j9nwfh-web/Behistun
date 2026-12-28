#!/bin/bash
# mkwrapper.sh "/path/to/PowerPC App.app" [ENV=VALUE ...]
# Makes a small native launcher bundle with the same name and icon that runs the PowerPC app through
# ROOT/behistun (Finder double-click, Dock, Spotlight,
# Launchpad all work; no Terminal window). ENV=VALUE pairs (e.g. OAH_GTB=1) are stored in the
# wrapper and exported before launch. Log: ~/Library/Logs/Behistun/<name>.log
# A Mac OS 9 application's launcher opens it in Classic (The Classic subsystem); CLASSIC_COLORS=1|2|4|8|16|32 is the
# color depth Classic has while that program runs.
# RL_PPC_COPY=1 (Behistun Launcher, for a Universal app): the launcher is "<name> (PowerPC).app" with
# its own bundle identifier and no document types, so the app itself keeps running natively by
# default and only this launcher runs its PowerPC version.
set -e
SRC="${1%/}"; shift || true
# a bare classic CFM application (Office 2004: "Microsoft Word", no bundle) is accepted too
BARE=
if [ ! -d "$SRC/Contents" ]; then
  if [ -f "$SRC" ] && [ "$(head -c 8 "$SRC" | tr -d '\0')" = "Joy!peff" ]; then BARE=1
  # a 68K Mac OS 9 application (its Finder type tells) or one with its code further in: the Classic subsystem opens it
  elif [ -f "$SRC" ] && [ "$(xattr -px com.apple.FinderInfo "$SRC" 2>/dev/null | head -1 | cut -c1-11)" = "41 50 50 4C" ]; then BARE=1
  else echo "not an app bundle or CFM application: $SRC" >&2; exit 1; fi
fi
ROOT="$(cd "$(dirname "$0")" && pwd -P)"
# where launchers and the space-free links go: a shared install (/Library/Behistun) that this user may
# write to (an administrator) puts them in /Applications/Behistun for every account; otherwise this
# user's ~/Applications/Behistun, with links in ROOT/apps or, if ROOT is read-only, ~/.behistun-apps
case "$ROOT" in "$HOME"/*) SHARED=;; *) SHARED=1;; esac
if [ -n "$SHARED" ] && [ -w "$ROOT" ] && { [ -w /Applications/Behistun ] || [ -w /Applications ]; }; then
  WDIR=/Applications/Behistun; LDIR="$ROOT/apps"
else
  WDIR="$HOME/Applications/Behistun"; LDIR="$ROOT/apps"; [ -w "$ROOT" ] || LDIR="$HOME/.behistun-apps"
fi
NAME=$(basename "$SRC" .app)
# the name in these characters only; a number for one that has none of them (Japanese)
latin() { local n; n=$(printf %s "$NAME" | LC_ALL=C tr -cd "$1"); echo "${n:-app$(printf %s "$NAME" | cksum | tr -cd 0-9)}"; }
PL="$SRC/Contents/Info.plist"; [ -f "$PL" ] || PL="$SRC/Contents/Info-macos.plist"; [ -n "$BARE" ] && PL=/dev/null
# (PlistBuddy prints "Error Reading File" on stdout: every bare Office app got that text as its
# bundle identifier, so Launch Services took Word, Excel, Entourage... for one application)
get() { [ -f "$PL" ] || return 0; /usr/libexec/PlistBuddy -c "Print :$1" "$PL" 2>/dev/null | grep -v "^Error" || true; }
ID=$(get CFBundleIdentifier); [ -n "$ID" ] || ID="local.behistun.$(latin A-Za-z0-9)"
# Launch Services refuses to open the versions it lists as needing Apple's Java 6 (CoreTypes'
# Exceptions.plist, LSMaximumVersionRequiringJava: Photoshop through CS5, Illustrator through CS6,
# InDesign through CS5.5...) whatever the bundle runs: their launcher failed with -10658 and the app
# never started. Such a launcher gets an identifier of its own.
EXC=/System/Library/CoreServices/CoreTypes.bundle/Contents/Resources/Exceptions.plist
if [ -f "$EXC" ] && /usr/libexec/PlistBuddy -c "Print :Additions:$ID:LSMaximumVersionRequiringJava" "$EXC" >/dev/null 2>&1; then
  ID="$ID.behistun"
fi
PPCCOPY=; [ "$RL_PPC_COPY" = 1 ] && [ -z "$BARE" ] && PPCCOPY=1
# (a normal launcher carries version + ".1" so Launch Services prefers it to the PowerPC original)
VSUF=.1; if [ -n "$PPCCOPY" ]; then NAME="$NAME (PowerPC)"; ID="$ID.behistun-ppc"; VSUF=; fi
ICON=$(get CFBundleIconFile)
# the creator code: apps that look for a running copy of themselves (Internet Explorer) compare
# process signatures, and a wrapper registered as '????' matched an unrelated app (IE activated it
# and quit at launch)
SIG=$(get CFBundleSignature)
[ -n "$SIG" ] && [ "$SIG" != "????" ] || SIG=$(head -c 8 "$SRC/Contents/PkgInfo" 2>/dev/null | tail -c 4)
# a single-file Classic app keeps its creator in the Finder info (Office 2004: MSWD, MDr1, OFR2...);
# the Office helpers find themselves by it and crashed at start under a wrapper registered as '????'
[ -z "$SIG" ] && [ -n "$BARE" ] && SIG=$(xattr -px com.apple.FinderInfo "$SRC" 2>/dev/null | tr -d ' \n' | cut -c9-16 | xxd -r -p | tr -d '\0')
case "$SIG" in ????) ;; *) SIG=;; esac; [ "$SIG" = "????" ] && SIG=
[ -n "$ICON" ] && case "$ICON" in *.icns) ;; *) ICON="$ICON.icns";; esac
SHORT=$(get CFBundleShortVersionString); VERS=$(get CFBundleVersion)
# space-free link to the real bundle (paths with spaces trip parts of the PowerPC side)
mkdir -p "$LDIR"
if [ -n "$BARE" ]; then LINK="$SRC"; else
LINK="$LDIR/$(latin A-Za-z0-9._-).app"
ln -sfn "$SRC" "$LINK"; fi
# apps that keep support folders next to themselves (AppleWorks Essentials, Starting Points...) look
# for them beside the running bundle: mirror the siblings next to the link too
PARENT=$(dirname "$SRC")
[ -n "$BARE" ] && PARENT=/Applications   # the bare app runs from its own folder
MIRROR=
# Only an app's own folder is mirrored: one with many items (Downloads, Desktop, /tmp) is not an app
# folder, and mirroring /tmp put thousands of links into the install's apps folder.
NSIB=$(ls -A "$PARENT" 2>/dev/null | wc -l | tr -d ' ')
case "$PARENT" in /Applications|$HOME/Applications|$HOME|$HOME/Desktop|$HOME/Downloads|$HOME/Documents|/tmp|/private/tmp|/) ;; *)
  if [ "${NSIB:-0}" -le 64 ]; then
  MIRROR=1
  for sib in "$PARENT"/*; do b=$(basename "$sib"); [ "$sib" = "$SRC" ] && continue
    case "$b" in *.app) continue;; esac
    [ -e "$LDIR/$b" ] || ln -sfn "$sib" "$LDIR/$b"; done   # -f: a dangling link from an older copy of the app
  fi;;
esac
W="$WDIR/$NAME.app"
q() { printf %q "$1"; }                                                            # a name with $ or " in a script,
x() { printf %s "$1" | sed 's/&/\&amp;/g; s/</\&lt;/g; s/>/\&gt;/g'; }             # one with & in a property list
rm -rf "$W"; mkdir -p "$W/Contents/MacOS" "$W/Contents/Resources"
# (cp -X below: an icon copied with its attributes carries a downloaded app's quarantine flag into the
# launcher, and macOS 27's Gatekeeper then blocks the unsigned launcher when a document is opened with it)
[ -n "$ICON" ] && [ -f "$SRC/Contents/Resources/$ICON" ] && cp -X "$SRC/Contents/Resources/$ICON" "$W/Contents/Resources/AppIcon.icns"
[ -n "$BARE" ] && { "$ROOT/rpython" "$ROOT/rsrc_icns.py" "$SRC" "$W/Contents/Resources/AppIcon.icns" ||
  "$ROOT/native/Behistun Subsystem for Classic.app/Contents/Resources/ClassicDockProxy" -icns "$SRC" "$W/Contents/Resources/AppIcon.icns"; } 2>/dev/null || true   # (a 32 x 32 Mac OS 9 icon)
: > "$W/Contents/Resources/behistun.env"
for kv in "$@"; do echo "export $kv" >> "$W/Contents/Resources/behistun.env"; done
cat > "$W/Contents/MacOS/launcher.sh" <<EOF
#!/bin/bash
# Behistun launcher for $(x "$NAME") (made by mkwrapper.sh)
HERE="\$(cd "\$(dirname "\$0")/.." && pwd)"
. "\$HERE/Resources/behistun.env"
export BEHISTUN_LAUNCHER="\$(dirname "\$HERE")"
mkdir -p "\$HOME/Library/Logs/Behistun"
LOG="\$HOME/Library/Logs/Behistun/"$(q "$NAME").log
[ -f "\$LOG" ] && mv -f "\$LOG" "\$LOG.old"
cd "$ROOT"
LINK=$(q "$LINK")
if [ ! -e "\$LINK" ] && [ "\$LINK" != $(q "$SRC") ]; then   # (a Mac OS 9 program is opened without a link: a missing one got a link to itself in its place)
  # the space-free link went away (Behistun was reinstalled): make it again, in the user's own
  # ~/.behistun-apps if the install folder is not writable for this account
  mkdir -p "\$(dirname "\$LINK")" 2>/dev/null
  ln -sfn $(q "$SRC") "\$LINK" 2>/dev/null || { mkdir -p "\$HOME/.behistun-apps"; LINK="\$HOME/.behistun-apps/\$(basename "\$LINK")"; ln -sfn $(q "$SRC") "\$LINK"; }
  if [ "$MIRROR" = 1 ]; then for sib in $(q "$PARENT")/*; do b=\$(basename "\$sib"); case "\$b" in *.app) continue;; esac
    [ -e "\$(dirname "\$LINK")/\$b" ] || ln -sfn "\$sib" "\$(dirname "\$LINK")/\$b" 2>/dev/null; done; fi
fi
exec ./behistun "\$LINK" > "\$LOG" 2>&1
EOF
chmod +x "$W/Contents/MacOS/launcher.sh"
# native front end: catches the launch odoc/pdoc (documents opened from Finder) and runs launcher.sh
cp -X "$ROOT/rlaunch" "$W/Contents/MacOS/launcher"
cat > "$W/Contents/Info.plist" <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
	<key>CFBundleExecutable</key><string>launcher</string>
	<key>CFBundleIdentifier</key><string>$ID</string>
	<key>CFBundleName</key><string>$(x "$NAME")</string>
	<key>CFBundleDisplayName</key><string>$(x "$NAME")</string>
	<key>CFBundlePackageType</key><string>APPL</string>
${SIG:+	<key>CFBundleSignature</key><string>$(x "$SIG")</string>
}	<key>CFBundleIconFile</key><string>AppIcon</string>
	<key>CFBundleShortVersionString</key><string>${SHORT:-1.0}</string>
	<key>CFBundleVersion</key><string>${VERS:-1}$VSUF</string>
	<key>LSMinimumSystemVersion</key><string>10.9</string>
	<key>NSHighResolutionCapable</key><false/>
	<key>NSCameraUsageDescription</key><string>$(x "$NAME") (a PowerPC app run by Behistun) uses the camera for video capture.</string>
	<key>NSMicrophoneUsageDescription</key><string>$(x "$NAME") (a PowerPC app run by Behistun) uses the microphone for sound input.</string>
	<key>NSLocalNetworkUsageDescription</key><string>This allows the PowerPC application to find file servers and other computers on your network.</string>
	<key>NSAppleEventsUsageDescription</key><string>$(x "$NAME") (a PowerPC app run by Behistun) works with other applications through Apple events (AppleScript, Send via Mail and the like).</string>
	<key>NSBonjourServices</key><array><string>_afpovertcp._tcp</string><string>_smb._tcp</string><string>_nfs._tcp</string><string>_webdav._tcp</string><string>_webdavs._tcp</string><string>_ftp._tcp</string><string>_rfb._tcp</string><string>_adisk._tcp</string><string>_odisk._tcp</string><string>_device-info._tcp</string><string>_ipp._tcp</string><string>_printer._tcp</string><string>_pdl-datastream._tcp</string><string>_http._tcp</string></array>
	<key>BehistunGuestApp</key><string>$(x "$SRC")</string>
</dict>
</plist>
EOF
# document / URL types of the guest app, so Finder can open documents with the wrapper
PB=/usr/libexec/PlistBuddy
# (a Mac OS 9 program has them in its resources: the Classic subsystem reads those)
[ -z "$BARE" ] || { PL=/tmp/mkw.$$.types; "$ROOT/native/Behistun Subsystem for Classic.app/Contents/MacOS/Classic" -types "$SRC" $PL 2>/dev/null || true; }
for key in CFBundleDocumentTypes CFBundleURLTypes UTExportedTypeDeclarations UTImportedTypeDeclarations; do
  [ -n "$PPCCOPY" ] && break      # the native app keeps its documents
  if $PB -x -c "Print :$key" "$PL" > /tmp/mkw.$$.plist 2>/dev/null; then
    $PB -c "Add :$key array" "$W/Contents/Info.plist" >/dev/null 2>&1
    $PB -c "Merge /tmp/mkw.$$.plist :$key" "$W/Contents/Info.plist" >/dev/null 2>&1 || true
  fi
done
# their icons
$PB -c "Print :CFBundleDocumentTypes" "$PL" 2>/dev/null | sed -n "s/.*CFBundleTypeIconFile = //p" | sort -u | while read -r ic; do
  for f in "$SRC/Contents/Resources/$ic" "$SRC/Contents/Resources/$ic.icns"; do if [ -f "$f" ]; then cp -X "$f" "$W/Contents/Resources/"; fi; done
done
rm -f /tmp/mkw.$$.plist /tmp/mkw.$$.types
# a shared launcher is for every account, whatever this shell's umask (077 over some ssh setups)
[ -n "$SHARED" ] && chmod -R go+rX "$W"
# (macOS 27 keeps the quarantine flag on the icons even through cp -X: take it off the launcher's own files)
xattr -dr com.apple.quarantine "$W" 2>/dev/null || true
touch "$W"
/System/Library/Frameworks/CoreServices.framework/Frameworks/LaunchServices.framework/Support/lsregister -f "$W"
echo "made $W -> $SRC ($*)"
