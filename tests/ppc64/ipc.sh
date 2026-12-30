#!/bin/bash
# ipc.sh ROOT: ipc.m between 32-bit programs on Snow Leopard (S), and 32-bit (3) and 64-bit (6) ones on Leopard, each serving each.
# ROOT has both subsystems and Xcode 3. No windows.
B="$(cd "${1:?the folder with both subsystems}" && pwd)"; H="$(cd "$(dirname "$0")" && pwd)"; T=$(mktemp -d); trap 'rm -rf "$T"' EXIT; export OAH_NO_ALERT=1 OAH_NO_SETTINGS=1; bad=0
for a in ppc ppc64; do "$B/behistun-dev" gcc -std=c99 -arch $a -o "$T/ipc-$a" "$H/ipc.m" -framework Foundation || exit 1; done
k() { case $1 in S) echo "0 ppc";; 3) echo "1 ppc";; 6) echo "1 ppc64";; esac; }
for s in S 3 6; do for c in S 3 6; do set -- $(k $s) $(k $c); n=32; [ $s = 6 ] && n=64
  (OAH_USE_LEOPARD=$1 perl -e 'alarm 40; exec @ARGV' "$B/behistun" "$T/ipc-$2" serve > "$T/s" 2>/dev/null) &
  for i in 1 2 3 4 5 6 7 8 9 10; do grep -q register "$T/s" 2>/dev/null && break; sleep 0.5; done; sleep 0.5
  got=$(OAH_USE_LEOPARD=$3 perl -e 'alarm 30; exec @ARGV' "$B/behistun" "$T/ipc-$4" client 2>/dev/null | tr '\n' ' '); wait; got="$got$(tail -1 "$T/s")"; rm -f "$T/s"
  want="DO: hé/$n/1.50 notes 1 port 0 45 big 0 70000 100011 empty 0 14 shm 1020304 sysv 3.25 "
  case "$got" in "${want}server: done 1 notes 1 shm beef sem 0 sysv 6.50") echo "ok  $s serves $c";; *) echo "BAD $s serves $c: $got"; bad=1;; esac
done; done; exit $bad
