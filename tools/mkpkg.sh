#!/bin/bash
# tools/mkpkg.sh [VERSION] - build "Behistun VERSION.pkg" in dist/, for Apple silicon
# Macs with macOS 11 or later (developed on macOS 27 Golden Gate). ppcx, the native translator, runs the
# PowerPC programs.
#
# The package contains only this project's files (no Apple software), like the repository:
#   /Applications/Behistun Launcher.app      the GUI, for every user
#   /Library/Behistun/Setup/                 install.sh, the patches, manifest and runtime files
# Its postinstall script finishes the install for every user (install.sh --system) when it finds
# the Snow Leopard export: next to the package, or in the logged-in user's Downloads or Desktop.
# Otherwise it opens Behistun Launcher, whose Behistun Setup asks for it.
set -e
umask 022
R="$(cd "$(dirname "$0")/.." && pwd)"
# Refuse to package a bin/ file whose sources changed after it was built (see tools/binstamp.sh).
"$R/tools/binstamp.sh" --check || [ -n "$BEHISTUN_ALLOW_STALE" ] || {
  echo "mkpkg: rebuild the files above and run tools/binstamp.sh --update NAME (or set BEHISTUN_ALLOW_STALE=1)"; exit 1; }
V="${1:-1.2.1}"
V="${V#v}"
NAME="Behistun"; PKGID=io.github.behistun.goldengate; HOSTARCH=arm64; OSMIN=11.0; OSBEFORE=99
PLATFORM="Apple Silicon Macs Running macOS 27 Golden Gate (Possibly compatible with macOS 11 through 26 but untested)"
NEEDS="a Mac OS X 10.6 Snow Leopard installation disc image"   # (in a sentence: "$NAME needs $NEEDS.")
W="$(mktemp -d /tmp/rmpkg.XXXXXX)"
trap 'rm -rf "$W"' EXIT
S="$W/root/Library/Behistun/Setup"
mkdir -p "$S" "$W/root/Applications" "$W/scripts" "$W/res" "$R/dist"
for d in import bin scripts bridges agents tools; do cp -R "$R/$d" "$S/"; done
# Leave out what git ignores in those folders: a developer's local files went into the package (scripts/apps:
# links to apps in the developer's home folder, dangling on every other Mac; Finder's .DS_Store files).
if git -C "$R" rev-parse --git-dir >/dev/null 2>&1; then
  git -C "$R" ls-files -o -i --exclude-standard --directory -- import bin scripts bridges agents tools |
    while IFS= read -r p; do rm -rf "$S/${p%/}"; done
fi
cp "$R/install.sh" "$R/uninstall.sh" "$R/LICENSE" "$R/RELEASE_NOTES.md" "$S/"
# The Snow Leopard side (export_from_sl.sh) stays in
# the Setup kit, and a copy the user can find goes to /Library/Behistun/Export Kits as the "Snow Leopard
# Export Kit": the folder to copy to the Snow Leopard Mac, with its own README. (The export kits are
# Behistun's own files, not apps: they are kept with it in /Library/Behistun, and Behistun Setup's
# Show Export Kit buttons show them there; earlier packages put them in /Applications/Behistun.)
KD="$W/root/Library/Behistun/Export Kits"
K="$KD/Snow Leopard Export Kit"
mkdir -p "$K"
cp -R "$R/import/sl/." "$K/"
cp "$R/import/manifest.tsv.gz" "$K/manifest.tsv.gz"
cp "$R/import/sl/README.txt" "$K/README.txt" 2>/dev/null || true
# (The install-disc import and the PowerPC Java import run inside Behistun Setup, from the Setup kit:
# no Terminal and no .command files for them.)
chmod 755 "$K"/*.sh "$K"/*.command
# the Tiger Export Kit: PowerPC Java from a PowerPC Mac running Tiger or Leopard (optional)
T="$KD/Tiger Export Kit"
mkdir -p "$T"
cp "$R/import/tiger/export_java_from_tiger.sh" "$R/import/tiger/Export from Tiger.command" "$R/import/tiger/README.txt" "$T/"
chmod 755 "$T"/*.sh "$T"/*.command
# the Leopard Export Kit: for the 64-bit subsystem and for iDVD support (ProKit) from a Mac running Leopard
L="$KD/Leopard Export Kit"
mkdir -p "$L"
cp "$R/import/leopard/export_from_leopard.sh" "$R/import/leopard/Export from Leopard.command" "$R/import/leopard/README.txt" \
   "$R/import/leopard/export_leopard64.sh" "$R/import/leopard/Export for 64-Bit PowerPC.command" "$R"/import/leopard/*.bom.gz "$L/"
chmod 755 "$L"/*.sh "$L"/*.command
rm -f "$S"/import/leopard/*.bom.gz      # (3.6 MB, only of use in the kit)
find "$S" -name .DS_Store -delete
cp -R "$R/bin/Behistun Launcher.app" "$W/root/Applications/"
/usr/libexec/PlistBuddy -c "Delete :BehistunRoot" "$W/root/Applications/Behistun Launcher.app/Contents/Info.plist" 2>/dev/null || true
/usr/libexec/PlistBuddy -c "Add :BehistunRoot string /Library/Behistun" "$W/root/Applications/Behistun Launcher.app/Contents/Info.plist"
/usr/libexec/PlistBuddy -c "Set :CFBundleShortVersionString $V" "$W/root/Applications/Behistun Launcher.app/Contents/Info.plist"   # the release shows in Get Info / About
codesign -f -s - "$W/root/Applications/Behistun Launcher.app" 2>/dev/null || true
# (Behistun Preference Pane Viewer is part of Behistun Launcher now: File > Preference Panes)

cat > "$W/scripts/postinstall" <<'EOF'
#!/bin/bash
# Behistun package: finish the install for every user account.
exec >> /Library/Logs/BehistunInstall.log 2>&1
echo "=== $(date) postinstall"
S=/Library/Behistun/Setup
chown -R root:wheel "$S"; chmod -R go-w "$S"
u=$(echo "show State:/Users/ConsoleUser" | /usr/sbin/scutil 2>/dev/null | awk '/^  Name :/ {print $3; exit}')
{ [ -n "$u" ] && [ "$u" != root ] && [ "$u" != loginwindow ]; } || u=$(stat -f %Su /dev/console)   # (/dev/console can stay root)
[ "$u" = loginwindow ] && u=""
export BEHISTUN_CONSOLE_USER="$u"; h=""
[ -n "$u" ] && [ "$u" != root ] && h=$(dscl . -read "/Users/$u" NFSHomeDirectory 2>/dev/null | awk '{print $2}')
EXPORT=""
for d in "$(dirname "$PACKAGE_PATH")" ${h:+"$h/Downloads" "$h/Desktop"}; do
  # (readable, not just there: macOS's privacy protection can keep this root script out of Downloads or the
  # Desktop, and a failed install.sh failed the whole package; Behistun Setup asks for it then)
  [ -z "$EXPORT" ] && [ -f "$d/Behistun-SL-export.tar.gz" ] && head -c 1 "$d/Behistun-SL-export.tar.gz" >/dev/null 2>&1 && EXPORT="$d/Behistun-SL-export.tar.gz"
done

if [ -d /Library/Behistun/System/Library/Frameworks/Carbon.framework ]; then
  echo "updating the existing install"
  "$S/install.sh" --update --system --no-apps; st=$?
  # Snow Leopard's files are damaged or incomplete (a Setup that didn't finish): every later package failed the
  # same way, with nothing on the screen that said why. Behistun Setup can repair it, so say so and open it.
  if [ $st != 0 ] && [ -n "$h" ]; then
    echo "the update failed ($st): Behistun Setup will be opened"
    st=0; opensetup=1
    note="Behistun was installed, but its subsystem for Mac OS X programs could not be updated. Please run Behistun Setup again with your Snow Leopard files. The reason is at the end of /Library/Logs/BehistunInstall.log."
  fi
elif [ -f /Library/Behistun/Classic/System/Library/CoreServices/SystemVersion.plist ] || [ -f /Library/Behistun/Leopard/System/Library/CoreServices/SystemVersion.plist ]; then
  # (before the export: one left in Downloads installed the Mac OS X subsystem, unasked, in an update)
  echo "updating Behistun and its other subsystems"
  "$S/install.sh" --base --system --no-apps; st=$?
elif [ -n "$EXPORT" ]; then
  echo "installing from $EXPORT"
  "$S/install.sh" "$EXPORT" --system --no-apps; st=$?
  # (Behistun Launcher and the Setup kit are installed either way: Behistun Setup can take the export again)
  [ $st = 0 ] || { echo "installing from the export failed ($st): Behistun Setup will ask for it"; "$S/install.sh" --base --system --no-apps; st=0; opensetup=1; }
else
  echo "no Snow Leopard export: what the subsystems share, then Behistun Setup asks which one to install"
  "$S/install.sh" --base --system --no-apps; st=$?
  opensetup=1
fi
chown -R root:admin "/Applications/Behistun Launcher.app"; chmod -R go-w,go+rX "/Applications/Behistun Launcher.app"
# not set up yet: open Behistun Launcher for the logged-in user, which opens Behistun Setup.
# When run from GUI Installer.app, wait until the user clicks Close (Installer exits) before opening.
if [ -n "$opensetup" ] && [ -n "$h" ]; then
  uid="$(id -u "$u")"
  show() {
    [ -z "$note" ] || /bin/launchctl asuser "$uid" /usr/bin/sudo -u "$u" /usr/bin/osascript -e "display alert \"Behistun Setup is needed\" message \"$note\""
    # (-chooser: Behistun Setup, also where a subsystem is there already)
    /bin/launchctl asuser "$uid" /usr/bin/sudo -u "$u" /usr/bin/open -a "/Applications/Behistun Launcher.app" ${note:+--args -chooser}
  }
  if /usr/bin/pgrep -x Installer >/dev/null 2>&1; then
    ( i=0; while /usr/bin/pgrep -x Installer >/dev/null 2>&1 && [ $i -lt 1200 ]; do /bin/sleep 0.5; i=$((i + 1)); done
      show ) </dev/null >/dev/null 2>&1 &
  else
    show </dev/null >/dev/null 2>&1 &
  fi
fi
# the separate viewer of earlier releases: its list is in Behistun Launcher now (File > Preference Panes)
rm -rf "/Applications/Behistun Preference Pane Viewer.app"
rm -rf "/Applications/Behistun/Mojave Export Kit"   # (the removed Rosetta engine's kit, from an older package)
# the import kits of earlier packages: Behistun Setup imports the install disc and PowerPC Java itself now
rm -rf "/Applications/Behistun/Snow Leopard Install DVD Import" "/Applications/Behistun/PowerPC Java Import"
rmdir /Applications/Behistun 2>/dev/null || true
echo "postinstall exit $st"
exit $st
EOF
chmod 755 "$W/scripts/postinstall"
# preinstall: an upgrade only adds and replaces files, so files an earlier release had in the kits (the
# Rosetta-era tools, renamed scripts) would stay behind. Both folders hold only this project's files.
cat > "$W/scripts/preinstall" <<'EOF'
#!/bin/bash
exec >> /Library/Logs/BehistunInstall.log 2>&1
echo "=== $(date) preinstall"
# Classic first: Mac OS 9 has to be shut down (its applications may ask to save), not killed. The notification asks
# each user's Behistun Subsystem for Classic to stop it. If it doesn't end, stop before anything is changed.
classic_uids() { ps -axww -o ruid=,command= | awk '$2 == "/Library/Behistun/ppcx" && /\/Resources\/TruBlueEnvironment/ {print $1}' | sort -u; }
classic_runs() { [ -n "$(classic_uids)" ]; }
if classic_runs; then
  echo "Shutting down Mac OS 9..."
  for uid in $(classic_uids); do
    /bin/launchctl asuser "$uid" /usr/bin/sudo -u "#$uid" /usr/bin/osascript -l JavaScript -e 'ObjC.import("Foundation"); $.NSDistributedNotificationCenter.defaultCenter.postNotificationNameObjectUserInfoDeliverImmediately("io.github.behistun.classic.stop", $(), $(), true)' </dev/null
  done
  i=0; while [ $i -lt 90 ] && classic_runs; do sleep 1; i=$((i + 1)); done
  if classic_runs; then
    echo "Classic is still running: nothing was installed"
    u=$(stat -f %Su /dev/console)
    [ "$u" = root ] || /bin/launchctl asuser "$(id -u "$u")" /usr/bin/sudo -u "$u" /usr/bin/osascript -e 'display alert "Classic is still running" message "Behistun was not updated and nothing was changed. Save your work in Mac OS 9 and stop Classic, then open the installer again."' </dev/null >/dev/null 2>&1 &
    exit 1
  fi
fi
# Stop any actively running Behistun apps, helpers, and translated PowerPC processes before upgrading
echo "Stopping running Behistun processes..."
# (by the program a process runs, at the start of its command line: a command that only names one of these files goes on.
# PowerPC apps with a window run as ~/Library/Caches/ppcx/apps/NAME.app and stay open, with the files they have)
stop() {
  local b='^(/Users/[^/ ]+)?/Library/Behistun'
  for pat in \
    "^(/Users/[^/ ]+)?/Applications/Behistun Launcher\.app/Contents/MacOS/Behistun Launcher" \
    "$b/native/Behistun Panel\.app/Contents/" \
    "$b/native/Behistun Media\.app/Contents/" \
    "$b/native/Behistun Subsystem for Classic\.app/Contents/MacOS/Classic" \
    "$b/native/Behistun /" \
    "$b/((Leopard|native)/)?ppcx(64)?( |$)" \
    "^/[^ ]*/Library/Caches/ppcx/apps/Preference Pane\.app/Contents/MacOS/Preference Pane " \
    "^/[^ ]*/Library/Caches/ppcx/apps/Python\.app/Contents/MacOS/Python .*/widgethost\.py" \
    "^(/bin/(ba)?sh )?(/Users/[^/ ]+)?/Library/Behistun/behistun( |$)"; do
    pkill "$1" -f "$pat" 2>/dev/null || true
  done
}
stop -TERM
sleep 1.5
stop -KILL
sleep 0.3
rm -rf "/Library/Behistun/Export Kits" /Library/Behistun/Setup
# (where the export kits of earlier packages were)
rm -rf "/Applications/Behistun/Snow Leopard Export Kit" "/Applications/Behistun/Leopard Export Kit" "/Applications/Behistun/Tiger Export Kit"
# the Launcher is replaced whole: an installed bundle keeps its folder's permissions otherwise (the
# owner-only one a umask 077 build installed stayed "damaged" after an upgrade)
rm -rf "/Applications/Behistun Launcher.app"
exit 0
EOF
chmod 755 "$W/scripts/preinstall"

# Everyone must be able to read the installed files, whatever the umask of the shell that runs this:
# under umask 077 the folders made above, and the files PlistBuddy and codesign rewrite, were owner-only,
# so once installed as root the export kits could not be opened ("you don't have permission to see its
# contents") and Behistun Launcher would not launch ("may be damaged or incomplete").
chmod -R u+rwX,go+rX,go-w "$W/root" "$W/scripts"

# Bundles are not relocatable: Behistun Launcher.app is in the payload twice (in /Applications and in
# Setup/bin, with the same bundle identifier). With relocation (pkgbuild's default) an upgrade over an
# installed copy sent both to /Applications and failed: "Behistun Launcher.app couldn't be moved to
# Applications because an item with the same name already exists".
pkgbuild --analyze --root "$W/root" "$W/components.plist" >/dev/null
i=0
while /usr/libexec/PlistBuddy -c "Print :$i:RootRelativeBundlePath" "$W/components.plist" >/dev/null 2>&1; do
  /usr/libexec/PlistBuddy -c "Delete :$i:BundleIsRelocatable" "$W/components.plist" >/dev/null 2>&1 || true
  /usr/libexec/PlistBuddy -c "Add :$i:BundleIsRelocatable bool false" "$W/components.plist"
  # Nor compared with an installed copy's version: Installer leaves out a bundle that is older than the one there,
  # preinstall then removes that one, and Behistun Launcher would be gone (going back to an earlier release).
  /usr/libexec/PlistBuddy -c "Set :$i:BundleIsVersionChecked false" "$W/components.plist"
  i=$((i + 1))
done
pkgbuild --root "$W/root" --scripts "$W/scripts" --component-plist "$W/components.plist" --identifier "$PKGID" --version "$V" \
         --install-location / --ownership recommended "$W/Behistun.pkg" >/dev/null

cat > "$W/res/welcome.html" <<EOF
<html><body style="font-family:-apple-system,Helvetica;font-size:13px">
<h2>$NAME</h2>
<p>Runs PowerPC Mac OS X applications and Mac OS 9 applications on $PLATFORM with a native arm64 translator called ppcx and system files from your own Mac OS X discs.</p>
<p>This package installs Behistun along with its launcher for every user account on this Mac.</p>
<p><b>No Apple software is included with Behistun.</b> After installing, Behistun Setup asks which
subsystem you want and walks you through gathering its dependencies. You can add the others at any time.</p>
<h3>Behistun Subsystem for 32-bit Mac OS X PowerPC</h3>
<p>Needs $NEEDS.</p>
<ul>
<li><b>Snow Leopard</b>: The Mac OS X 10.6 Snow Leopard dependencies can be gathered either from an installation disc
or exported from a real Mac running it via the included <i>Snow Leopard Export Kit</i>.</li>
<li><b>Snow Leopard Updates</b>: If the included Snow Leopard files are not from 10.6.8, the update files are needed.
These can be downloaded directly from Apple with this setup program or you can provide your own copies.</li>
<li><b>PowerPC Java</b> (Optional): These packages are needed for any PowerPC applications that rely upon old versions
of Java. These can be downloaded directly from Apple with this setup program or you can provide your own copies.</li>
<li><b>iDVD Support</b> (Optional): These are packages needed to run certain PowerPC frameworks not included on Snow
Leopard for applications such as iDVD. These packages require providing a Mac OS X 10.5 Leopard installation disc
image (or an export from a Mac running Leopard).</li>
</ul>
<h3>Behistun Subsystem for 64-bit Mac OS X PowerPC</h3>
<p>Runs applications with 64-bit PowerPC code. Needs a Mac OS X 10.5 Leopard installation disc image and Apple's updates
for it, which this setup program can download directly from Apple. It doesn't need Snow Leopard.</p>
<h3>Behistun Subsystem for Classic</h3>
<p>Runs Mac OS 9 applications. Needs a Mac OS X 10.4 Tiger installation disc for PowerPC Macs (or an export from a Mac running
Tiger) and Mac OS 9.1 or later. It doesn't need Snow Leopard.</p>
<p>Packages downloaded from Apple are kept in a directory called "Behistun Downloads" underneath your account's home
directory.</p>
</body></html>
EOF
cat > "$W/res/conclusion.html" <<'EOF'
<html><body style="font-family:-apple-system,Helvetica;font-size:13px">
<h2>Installed</h2>
<p>If no subsystem is set up yet, Behistun Setup will now open. After Behistun is set up, you'll be able to run your applications in the
<b>Behistun Launcher</b>.</p>
<p>To uninstall Behistun, in the menubar of the Behistun Launcher, click: File &rsaquo; Uninstall Behistun</p>
</body></html>
EOF
cat > "$W/dist.xml" <<EOF
<?xml version="1.0" encoding="utf-8"?>
<installer-gui-script minSpecVersion="2">
    <title>$NAME $V</title>
    <welcome file="welcome.html" mime-type="text/html"/>
    <conclusion file="conclusion.html" mime-type="text/html"/>
    <options customize="never" require-scripts="true" rootVolumeOnly="true" hostArchitectures="$HOSTARCH"/>
    <volume-check><allowed-os-versions><os-version min="$OSMIN" before="$OSBEFORE"/></allowed-os-versions></volume-check>
    <domains enable_anywhere="false" enable_currentUserHome="false" enable_localSystem="true"/>
    <choices-outline><line choice="default"><line choice="$PKGID"/></line></choices-outline>
    <choice id="default"/>
    <choice id="$PKGID" visible="false"><pkg-ref id="$PKGID"/></choice>
    <pkg-ref id="$PKGID" version="$V" onConclusion="none">Behistun.pkg</pkg-ref>
</installer-gui-script>
EOF
OUT="$R/dist/$NAME $V.pkg"
productbuild --distribution "$W/dist.xml" --resources "$W/res" --package-path "$W" "$OUT" >/dev/null
echo "built $OUT ($(du -h "$OUT" | cut -f1))"
