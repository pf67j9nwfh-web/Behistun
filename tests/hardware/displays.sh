#!/bin/bash
# displays.sh APP [PRIMARY]: for a Mac with real displays (a virtual machine's display has no gamma table of its own).
# Starts a PowerPC app, watches every display's gamma table, mode, place and capture until the app quits, and says
# whether each display is as it was before. Use a full-screen game, and quit it with its own Quit command.
# PRIMARY: a display number (the first lines printed) to make the main one meanwhile; put back afterwards.
# BEHISTUN=/path/to/behistun: another copy than the installed one. What a monitor makes of a correct signal
# can only be seen by looking at it.
cd "$(dirname "$0")" || exit 1
[ -d "$1" ] || { sed -n '2,7s/^# //p' "$0"; exit 2; }
T=$(mktemp -d) || exit 1; put=
trap '[ -z "$put" ] || "$T/primary" $put > /dev/null; rm -rf "$T"' EXIT
for p in displaywatch primary; do cc -O2 -w -framework ApplicationServices $p.c -o "$T/$p" || exit 1; done
[ -z "$2" ] || { put=$("$T/primary") && "$T/primary" "$2" > /dev/null || exit 1; sleep 2; }
"$T/displaywatch" & w=$!
sleep 1
"${BEHISTUN:-/Library/Behistun/behistun}" "$1" > "$T/log" 2>&1
sleep 3; kill $w; wait $w
