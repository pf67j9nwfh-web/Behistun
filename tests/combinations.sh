#!/bin/bash
# combinations.sh ROOT [classic]: every combination of installed subsystems (seven), with windows, mouse and keyboard.
#   ROOT is a test folder with all three and Xcode 3 (not /Library/Behistun: its parts are moved away and back).
#   classic: Mac OS 9 runs already, with an empty SimpleText window at the left (28,24 to 620,1300), whose text gets replaced. Without it only the
#   three combinations without Classic are tried. Hands off the mouse and keyboard; the clipboard's text is put back.
# In each: programs of the subsystems draw, print, play a sound, use the network and get a document; every pair of them, this Mac's
# clipboard and SimpleText in Mac OS 9 copy to each other, and text is dragged between them. subsystems.sh tests what runs where.
R="$(cd "${1:?the folder with all subsystems}" && pwd)"; CH="$2"; PID_C9=$(pgrep -f TruBlueEnvironment | head -1); [ "$R" != /Library/Behistun ] || { echo "not the installed one"; exit 2; }
HERE="$(cd "$(dirname "$0")" && pwd)"; T=$(mktemp -d /tmp/combi.XXXXXX); A="$R/.away"; export LANG=en_US.UTF-8 OAH_NO_ALERT=1 OAH_NO_SETTINGS=1; ok=0; bad=0; PIDS=
is() { if [ "$2" = "$3" ]; then ok=$((ok + 1)); else bad=$((bad + 1)); echo "BAD $c: $1: [$2], not [$3]"; false; fi; }
back() { [ -d "$A" ] && for f in "$A"/*; do [ -e "$f" ] && mv "$f" "$R/"; done; rmdir "$A" 2>/dev/null; }
done_() { kill $PIDS $WEB 2>/dev/null; back; pbcopy < "$T/clip"; rm -rf "$T"; }
pbpaste > "$T/clip"; trap done_ EXIT; trap 'exit 1' INT TERM
clang -w -O1 -framework Cocoa -framework ApplicationServices -framework Vision -o "$T/probe" "$HERE/e2e/probe.m" || exit 1
clang -w -o "$T/ae" "$HERE/goldengate/aesend.c" -framework CoreServices -framework ApplicationServices || exit 1
P="$T/probe"; M="$T/combo.app/Contents"; mkdir -p "$M/MacOS"
for a in ppc ppc64; do "$R/behistun-dev" gcc-4.0 -arch $a -w -isysroot /Developer/SDKs/MacOSX10.5.sdk -mmacosx-version-min=10.4 -framework Cocoa -framework Carbon -o "$T/$a" "$HERE/ppc/combo/main.m" || exit 1; done
"$R/behistun-dev" lipo -create "$T/ppc" "$T/ppc64" -o "$M/MacOS/combo"
echo '<plist version="1.0"><dict><key>CFBundleExecutable</key><string>combo</string><key>CFBundleIdentifier</key><string>io.github.behistun.test.combo</string><key>CFBundlePackageType</key><string>APPL</string><key>CFBundleDocumentTypes</key><array><dict><key>CFBundleTypeExtensions</key><array><string>txt</string></array><key>CFBundleTypeRole</key><string>Viewer</string></dict></array></dict></plist>' > "$M/Info.plist"
clang -w -framework Cocoa -framework Carbon -o "$T/native" "$HERE/ppc/combo/main.m" || exit 1
mkdir "$T/web"; echo "page of this Mac" > "$T/web/p.txt"; echo one > "$T/one.txt"; echo two > "$T/two.txt"
WP=$((20000 + $$ % 20000)); (cd "$T/web" && exec python3 -m http.server --bind 127.0.0.1 $WP) >/dev/null 2>&1 & WEB=$!; sleep 1
waitfor() { local i; for i in $(seq ${3:-60}); do grep -q "$2" "$1" 2>/dev/null && return 0; sleep 0.5; done; return 1; }
last() { sleep 0.8; tail -1 "$T/$1.log"; }
# the mouse is pressed only where the topmost window is the test's own, and keys are sent only to it: the user's windows stay untouched
own() { [ "$("$P" top $(at $1))" = "$(pid $1)" ]; }
front() { local i; for i in 1 2 3 4; do osascript -e "tell application \"System Events\" to set frontmost of (first process whose unix id is $(pid $1)) to true" >/dev/null 2>&1; sleep 0.4
  own $1 && "$P" click $(at $1) >/dev/null; sleep 0.4; own $1 && [ "$("$P" front)" = "$(pid $1)" ] && return 0; done; return 1; }
key() { front $1 && "$P" key $2 c >/dev/null || echo "   ($1 doesn't come to the front: top $("$P" top $(at $1)), front $("$P" front), it is $(pid $1))"; }
drag() { front $2 && front $1 && own $2 && "$P" drag $(at $1) $(at $2) 30 20 >/dev/null; }
pid() { eval echo \$PID_$1; }
at() { case $1 in M64) echo 820 340;; S32) echo 820 590;; L32) echo 1120 590;; L64) echo 1420 590;; C9) echo 300 1000;; esac; }
# keys (with Command) in SimpleText, clicked to the front first
os9() { local k f; own C9 || { echo "   (SimpleText is covered: top $("$P" top $(at C9)))"; return; }; "$P" click $(at C9) >/dev/null; sleep 0.8
  for k; do f=$("$P" front); [ "$f" = $PID_C9 ] && "$P" key $k c >/dev/null || echo "   (key $k not sent to Mac OS 9: front $f)"; sleep 0.6; done; }
os9x() { [ "$("$P" front)" = $PID_C9 ] || os9; [ "$("$P" front)" = $PID_C9 ] && "$P" key 124 >/dev/null && sleep 0.2 && "$P" type x >/dev/null; sleep 0.4; }
win() { "$P" windows $1 | awk '$6 == 0 && $7 == 1 && $4 >= 240 {print $1; exit}'; }
draws() { local i g; for i in 1 2 3 4 5 6 7 8; do g=$("$P" stats "$(win $1)"); echo "$g" | awk '{exit !($1 >= 240 && $6 > 5 && $5 < 50)}' && { echo yes; return; }; sleep 0.5; done; echo "$g"; }      # (a new window has no picture yet at times)
start() { # NAME PROGRAM LEOPARD EXPECTED
  local x=700; [ $1 = L32 ] && x=1000; [ $1 = L64 ] && x=1300
  env ${3:+OAH_USE_LEOPARD=$3} "$R/behistun" "$T/$2" $1 $x 500 http://127.0.0.1:$WP/p.txt > "$T/$1.log" 2>"$T/$1.err" </dev/null & eval PID_$1=$!; PIDS="$PIDS $!"
  waitfor "$T/$1.log" ^ready; is "$1 starts" "$(grep ^up "$T/$1.log")" "up $4"; is "$1 prints" "$(grep ^print "$T/$1.log")" "print 1 pdf"
  is "$1 plays a sound" "$(grep ^sound "$T/$1.log")" "sound 1"; is "$1 network" "$(grep ^network "$T/$1.log")" "network page of this Mac"
  is "$1 draws" "$(draws $(pid $1))" yes
}
for c in ${COMBOS:-C XC LC XLC X L XL}; do
  case $c in *C*) [ -n "$CH" ] || continue;; esac
  case $c in *X*) X=1;; *) X=;; esac; case $c in *L*) L=1;; *) L=;; esac; case $c in *C*) C=1;; *) C=;; esac
  back; mkdir "$A"; [ -n "$X" ] || for f in System Library usr gtb private Developer; do mv "$R/$f" "$A/"; done; [ -n "$L" ] || mv "$R/Leopard" "$A/"
[ -n "$C" ] || mv "$R/Classic" "$A/"
  N=; PIDS=; [ -n "$C" ] && is "Mac OS 9 runs" "${PID_C9:+yes}" yes
  [ -n "$X" ] && { start S32 ppc "" "10.6.8 32"; N="$N S32"; }
  [ -n "$L" ] && { start L32 ppc 1 "10.5.8 32"; start L64 ppc64 "" "10.5.8 64"; N="$N L32 L64"; }
  "$T/native" M64 700 250 > "$T/M64.log" 2>/dev/null </dev/null & PID_M64=$!; PIDS="$PIDS $!"; waitfor "$T/M64.log" ^ready; N="$N M64"      # one of this Mac's own programs
  for a in $N; do   # from each to every other one
    key $a 8; is "$a copies" "$(last $a)" "copied 1"; [ $a = M64 ] || { front M64; sleep 0.5; is "$a to this Mac" "$(pbpaste)" "copy from $a"; }
    for b in $N; do [ $a = $b ] || { key $b 9; is "copy $a to $b" "$(last $b)" "paste copy from $a"; }; done
    [ $a = M64 ] || { front M64; printf "for $a é日" | pbcopy; key $a 9; is "this Mac to $a" "$(last $a)" "paste for $a é日"; }
    for b in $N; do [ $a = $b ] || { drag $a $b; sleep 1; is "drag $a to $b" "$(last $b)" "drop drag from $a"; }; done
  done
  if [ -n "$X$L" ]; then   # an app with both kinds of code: a document at its start, another one while it runs
    "$R/behistun" "$T/combo.app" "$T/one.txt" > "$T/app.log" 2>/dev/null </dev/null & a=$!; PIDS="$PIDS $a"; waitfor "$T/app.log" ^ready; sleep 1
    e="10.6.8 32"; [ -n "$L" ] && e="10.5.8 64"; is "the app starts" "$(grep ^up "$T/app.log")" "up $e"; is "a document" "$(grep ^open "$T/app.log")" "open one.txt"
    "$T/ae" pid $a "$T/two.txt" >/dev/null 2>&1; waitfor "$T/app.log" two 30; is "a second document" "$(grep ^open "$T/app.log" | tail -1)" "open two.txt"
    kill $a 2>/dev/null
  fi
  [ -z "$C" ] || for a in $N; do   # SimpleText and each of the others, both ways. (An x is added in Mac OS 9, so what comes back was really there. A copy goes out once the clipboard has been still for a second: clip.c)
    key $a 8; sleep 1.5; os9 0 9; os9x; os9 0 8; front M64; sleep 1; is "copy $a to Mac OS 9 and from there" "$(pbpaste)" "copy from ${a}x"
    key $a 9; is "copy Mac OS 9 to $a" "$(last $a)" "paste copy from ${a}x"
    front M64; printf "Mac é" | pbcopy; os9 0 9; os9 0 8; front $a; is "accents in Mac OS 9" "$(pbpaste)" "Mac é"
    os9 0; "$P" key 51 >/dev/null; sleep 0.3; front $a && own C9 && "$P" drag $(at $a) $(at C9) 30 20 >/dev/null; sleep 2; os9x; os9 0 8; front M64; sleep 1; is "drag $a to Mac OS 9" "$(pbpaste)" "drag from ${a}x"
    front $a; os9 0; own $a && "$P" drag 25 56 $(at $a) 30 20 400 >/dev/null; sleep 2; is "drag Mac OS 9 to $a" "$(last $a)" "drop drag from ${a}x"
  done
  for a in $N; do key $a 12; for i in 1 2 3 4 5 6 7 8 9 10; do kill -0 $(pid $a) 2>/dev/null || break; sleep 0.5; done; is "$a quits" "$(last $a)" quit; done
  kill $PIDS 2>/dev/null; echo "$c done: $ok ok, $bad bad so far"
done
[ $bad = 0 ]
