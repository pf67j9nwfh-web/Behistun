#!/bin/bash
# uninstall.sh - remove a Behistun install: its folder, helper agents and Behistun Launcher.
# usage: uninstall.sh [--root DIR] [--yes]
#        sudo uninstall.sh --system [--yes]      (the install for every user: /Library/Behistun)
# Apps you patched with behistun_patch.py keep only a small launcher stub; restore them first with
#   python ROOT/behistun_patch.py --unpatch /path/App.app   (or Unpatch in Behistun Launcher)
ROOT="$HOME/Library/Behistun"; YES=0; SYSTEM=0
while [ $# -gt 0 ]; do case "$1" in --root) ROOT="$2"; shift;; --yes) YES=1;; --system) SYSTEM=1; ROOT=/Library/Behistun;; esac; shift; done
if [ $SYSTEM = 1 ]; then
  [ "$(id -u)" = 0 ] || { echo "--system needs root: sudo $0 --system"; exit 1; }
  AGENTDIR=/Library/LaunchAgents; APPDIR=/Applications
else
  AGENTDIR="$HOME/Library/LaunchAgents"; APPDIR="$HOME/Applications"
fi
[ -x "$ROOT/behistun" ] || [ -d "$ROOT/Setup" ] || { echo "no Behistun install at $ROOT"; exit 1; }
if [ $YES = 0 ]; then
  read -r -p "Remove $ROOT, its launch agents and Behistun Launcher.app? [y/N] " a
  case "$a" in y|Y|yes) ;; *) echo "cancelled"; exit 0;; esac
fi
# Drain Version Cue and its database before removing the translator or support files.
if [ -f "$ROOT/tools/install_versioncue.py" ]; then
  if [ "$SYSTEM" = 1 ]; then vcargs=(--all-users); else vcargs=(--user "$(id -un)"); fi
  # (ROOT/rpython: macOS 12.3 and later have no /usr/bin/python)
  if ! "$ROOT/rpython" "$ROOT/tools/install_versioncue.py" --root "$ROOT" --remove "${vcargs[@]}"; then
    echo "Version Cue has not finished stopping; Behistun was not removed." >&2
    exit 1
  fi
fi
for a in "$AGENTDIR"/com.behistun.ppc.*.plist; do
  [ -f "$a" ] || continue
  if [ $SYSTEM = 1 ]; then
    for uid in $(ps -axo uid=,comm= | awk '/loginwindow/{print $1}' | sort -u); do
      launchctl bootout "gui/$uid/$(basename "$a" .plist)" 2>/dev/null
    done
  else
    launchctl unload "$a" 2>/dev/null
  fi
  rm -f "$a"
done
# Remove per-user auto-patch LaunchAgent if enabled in Behistun Launcher
if [ $SYSTEM = 1 ]; then
  for u in $(dscl . -list /Users 2>/dev/null | grep -v "^_"); do
    h=$(dscl . -read "/Users/$u" NFSHomeDirectory 2>/dev/null | awk "{print \$2}")
    ap="$h/Library/LaunchAgents/com.behistun.autopatch.plist"
    [ -f "$ap" ] || continue
    uid=$(id -u "$u" 2>/dev/null || true)
    [ -n "$uid" ] && launchctl bootout "gui/$uid/com.behistun.autopatch" 2>/dev/null || true
    rm -f "$ap"
  done
else
  ap="$HOME/Library/LaunchAgents/com.behistun.autopatch.plist"
  if [ -f "$ap" ]; then launchctl unload "$ap" 2>/dev/null; rm -f "$ap"; fi
fi
pkill -f "$ROOT/ppcx " 2>/dev/null   # (PowerPC programs still running)
rm -rf "$APPDIR/Behistun Launcher.app"
rm -rf "$APPDIR/Behistun Preference Pane Viewer.app"
rm -rf "$ROOT"
[ $SYSTEM = 1 ] && { pkgutil --forget io.github.behistun.catalina >/dev/null 2>&1; pkgutil --forget io.github.behistun.goldengate >/dev/null 2>&1; }
echo "Behistun removed. (Launcher apps in $APPDIR/Behistun, if any, can be deleted too.)"
