#!/bin/bash
# subsystems.sh ROOT: every combination of installed subsystems (seven, and none) decides right what runs where.
#   ROOT has all three, and Xcode 3 in one of them. No windows: what opens Classic or Setup is only tried without them.
# Each combination is a folder of links to ROOT's parts (X: Snow Leopard, 32-bit; L: Leopard, 64-bit; C: Classic).
R="$(cd "${1:?the folder with all subsystems}" && pwd)"; T=$(mktemp -d "${TMPDIR:-/tmp}/subsys.XXXXXX"); T=$(cd "$T" && pwd -P); trap 'rm -rf "$T"' EXIT
REPO="$(cd "$(dirname "$0")/.." && pwd)"; export HOME="$T/home" OAH_NO_ALERT=1 PPCX_UI_ELEMENT=1; mkdir -p "$HOME/Library/Application Support/Behistun/Settings"
unset OAH_USE_LEOPARD OAH_SAVER_LEOPARD OAH_PANEL_LEOPARD; G="$HOME/Library/Application Support/Behistun/Settings/global.env"
ok=0; bad=0
is() { if [ "$2" = "$3" ]; then ok=$((ok + 1)); else bad=$((bad + 1)); echo "BAD $1: $2, not $3"; fi; }
cat > "$T/w.c" <<'C'
#include <stdio.h>
#include <string.h>
#include <unistd.h>
int main(int c, char **a) { if (c > 1) { execv(a[1], a + 1); perror(a[1]); return 1; }
    char l[300], v[20] = "?"; int k = 0; FILE *f = fopen("/System/Library/CoreServices/SystemVersion.plist", "r");
    while (f && fgets(l, sizeof l, f)) { if (k) { sscanf(l, " <string>%19[0-9.]", v); break; } k = strstr(l, "<key>ProductVersion<") != 0; }
    printf("%s %d\n", v, (int)sizeof(long) * 8); return 0; }
C
"$R/behistun-dev" gcc -arch ppc -o "$T/p32" "$T/w.c" && "$R/behistun-dev" gcc -arch ppc64 -o "$T/p64" "$T/w.c" && "$R/behistun-dev" gcc -arch ppc -arch ppc64 -o "$T/both" "$T/w.c" || { echo "the test programs can't be built"; exit 1; }
run() { local o s; o=$("$D/behistun" "$@" 2>/dev/null </dev/null); s=$?; [ $s = 0 ] && echo "$o" || echo "exit $s"; }
for c in none X L C XL XC LC XLC; do
  D="$T/$c"; mkdir "$D"
  for f in "$R"/*; do n=${f##*/}
    case "$n" in behistun|native) ;; Leopard) case $c in *L*) ln -s "$f" "$D/";; esac;; Classic) case $c in *C*) ln -s "$f" "$D/";; esac;;
      System|Library|usr|gtb|private|Developer) case $c in *X*) ln -s "$f" "$D/";; esac;; *) ln -s "$f" "$D/";; esac; done
  cp "$REPO/scripts/behistun" "$D/"; mkdir "$D/native"; for f in "$R/native"/*; do case "$f" in *"for Classic.app") ;; *) ln -s "$f" "$D/native/";; esac; done
  case $c in *X*) X=1;; *) X=;; esac; case $c in *L*) L=1;; *) L=;; esac
  for u in "" 0 1; do for how in environment settings; do
    [ -z "$u" ] && [ $how = settings ] && continue
    rm -f "$G"; unset OAH_USE_LEOPARD; [ -n "$u" ] && { [ $how = settings ] && echo "OAH_USE_LEOPARD=$u" > "$G" || export OAH_USE_LEOPARD=$u; }
    a="10.6.8 32"; [ -n "$X" ] || a="10.5.8 32"; [ -n "$L" ] && [ "$u" = 1 ] && a="10.5.8 32"; [ -n "$X$L" ] || a="exit 78"
    b="10.5.8 64"; [ -n "$L" ] || b="exit 78"
    d=$b; [ -n "$X" ] && { [ -z "$L" ] || [ "$u" = 0 ]; } && d="10.6.8 32"
    w="$c, Leopard=${u:-unset}${u:+ ($how)}"
    is "$w, 32-bit" "$(run "$T/p32")" "$a"; is "$w, 64-bit" "$(run "$T/p64")" "$b"; is "$w, both" "$(run "$T/both")" "$d"
  done; done; rm -f "$G"; unset OAH_USE_LEOPARD
  is "$c, an Intel program" "$(run /bin/ls)" "$([ -n "$X$L" ] && echo "exit 86" || echo "exit 78")"
  printf 'Joy!peffpwpcInterfaceLib' > "$T/nine"; is "$c, a Mac OS 9 program without Classic" "$(run "$T/nine")" "exit 86"
  if [ -n "$X$L" ]; then v=2.6; [ -n "$X" ] || v=2.5; is "$c, Python" "$("$D/rpython" -c 'import sys; print sys.version[:3]' 2>/dev/null)" $v; fi
  # a program starts another one: the child stays in the parent's subsystem if it can
  [ $c != XL ] || { is "$c, 32-bit starts 64-bit" "$(run "$T/p32" "$T/p64")" "10.5.8 64"; is "$c, 64-bit starts 32-bit" "$(run "$T/p64" "$T/p32")" "10.5.8 32"
    is "$c, 32-bit starts both" "$(run "$T/p32" "$T/both")" "10.6.8 32"; is "$c, there and back" "$(run "$T/p32" "$T/p64" "$T/p32" "$T/p32")" "10.5.8 32"; }
  [ $c != X ] || is "$c, 32-bit starts 64-bit" "$("$D/behistun" "$T/p32" "$T/p64" 2>&1 | grep -c "Bad CPU type")" 1
done
echo "$ok ok, $bad bad"; [ $bad = 0 ]
