#!/bin/bash
# same.sh ROOT: fw.m (frameworks) and posix.c (system calls) print the same as 32-bit programs on Snow Leopard, and as 32-bit
# and 64-bit ones on Leopard. ROOT has both subsystems and Xcode 3. No windows. (posix.c built with this Mac's clang shows what is native)
B="$(cd "${1:?the folder with both subsystems}" && pwd)"; H="$(cd "$(dirname "$0")" && pwd)"; T=$(mktemp -d); trap 'rm -rf "$T"' EXIT; export OAH_NO_ALERT=1 OAH_NO_SETTINGS=1 PPCX_UI_ELEMENT=1; bad=0
F="-framework Foundation -framework CoreData -framework CoreServices -framework SystemConfiguration -framework DiskArbitration -framework Security -framework IOKit -lsqlite3 -lz"
for p in fw.m posix.c; do
  for a in ppc ppc64; do "$B/behistun-dev" gcc -std=gnu99 -w -arch $a -o "$T/$a" "$H/$p" $([ $p = fw.m ] && echo $F) 2>/dev/null || { echo "BAD $p: not built"; exit 1; }; done
  for x in "0 ppc" "1 ppc" "1 ppc64"; do set -- $x; OAH_USE_LEOPARD=$1 perl -e 'alarm 90; exec @ARGV' "$B/behistun" "$T/$2" 2>/dev/null | sed -e 's/tort\.[A-Za-z0-9]*//' -e '/^context /d' -e 's/^\(sendfile 0 10\).*/\1/' > "$T/$1$2"; done   # (Leopard has no contexts in 64-bit programs)
  for x in 1ppc 1ppc64; do if [ -s "$T/$x" ] && diff "$T/0ppc" "$T/$x"; then echo "ok  $p $x"; else echo "BAD $p $x"; bad=1; fi; done
  grep -q -E "EXC|^end|^system 0" "$T/0ppc" && ! grep EXC "$T/0ppc" || { echo "BAD $p"; bad=1; }
done
# graphics, media, text and URLs (gfx.m): 32-bit and 64-bit programs on Leopard. (10.6 draws a little differently, 64-bit Leopard writes no PICT)
for a in ppc ppc64; do "$B/behistun-dev" gcc -std=gnu99 -w -arch $a -o "$T/g" "$H/gfx.m" -framework Cocoa -framework QuartzCore -framework Accelerate -framework AudioToolbox 2>/dev/null; OAH_USE_LEOPARD=1 perl -e 'alarm 90; exec @ARGV' "$B/behistun" "$T/g" 2>/dev/null | grep -v "^cg \|pict" > "$T/g$a"; done
if [ "$(tail -1 "$T/gppc64")" = end ] && ! grep EXC "$T/gppc64" && diff "$T/gppc" "$T/gppc64"; then echo "ok  gfx.m"; else echo "BAD gfx.m"; bad=1; fi
for x in "0 ppc" "1 ppc" "1 ppc64"; do set -- $x; "$B/behistun-dev" gcc -w -arch $2 -o "$T/s" "$H/spell.m" -framework Cocoa
  r=$(OAH_USE_LEOPARD=$1 perl -e 'alarm 90; exec @ARGV' "$B/behistun" "$T/s" 2>/dev/null); [ "$r" = "misspelled at 6, 5 long, guess 1" ] && echo "ok  spell.m $1$2" || { echo "BAD spell.m $1$2: $r"; bad=1; }; done
exit $bad
