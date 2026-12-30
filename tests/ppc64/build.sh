#!/bin/bash
# build.sh OUT [test ...]: tests/ppc and isa64 as 64-bit PowerPC programs. Run on a Snow Leopard Mac with Xcode 3 and the 10.5 SDK.
cd "$(dirname "$0")" || exit 1; OUT="$1"; shift; mkdir -p "$OUT" || exit 1; export OUT="$(cd "$OUT" && pwd)"
SDK=/Developer/SDKs/MacOSX10.5.sdk; export SDK; [ -d $SDK ] || { echo "no $SDK"; exit 1; }
gzip -dc isa64.c.gz > "$OUT/isa64.c"; gcc -w -arch ppc64 -isysroot $SDK -mmacosx-version-min=10.5 -O1 -o "$OUT/isa64" "$OUT/isa64.c"; rm "$OUT/isa64.c"
for t in highq.c gcq.m gcthr.m gcreg.m memq.c faults.c; do F="-framework CoreServices"; [ ${t#gc} != $t ] && F="-fobjc-gc-only -framework Foundation"; gcc -w -arch ppc64 -isysroot $SDK -mmacosx-version-min=10.5 -O1 -o "$OUT/64${t%.*}" $t $F; done
cd ../ppc || exit 1
one() { f=$1; t=${f%.*}; cc=gcc; case $f in *.cpp|*.mm) cc=g++;; esac; F=
  # (its frameworks: the ones it includes, and the -framework and -l its comments name)
  for x in $(sed -n 's/^ *# *\(include\|import\) *<\([A-Za-z]*\)\/.*/\2/p;s/^ *#include <\([A-Za-z]*\)\/.*/\1/p;s/^ *#import <\([A-Za-z]*\)\/.*/\1/p' $f; grep -o -- '-framework [A-Za-z]*' $f | awk '{print $2}'); do
    [ -d $SDK/System/Library/Frameworks/$x.framework ] && F="$F -framework $x"; done
  for l in $(grep -oE -- ' -l[a-z0-9.]+' $f | sort -u); do F="$F $l"; done
  $cc -w -arch ppc64 -isysroot $SDK -mmacosx-version-min=10.5 -O1 -o "$OUT/$t" $f $F > "$OUT/$t.log" 2>&1 && rm "$OUT/$t.log"; }
export -f one
[ $# = 0 ] && set -- $(ls *.c *.m *.cpp *.mm 2>/dev/null)
printf '%s\n' "$@" | xargs -P2 -n1 -I% bash -c 'one %'
echo "$(ls "$OUT" | grep -vc '\.log$') built, $(ls "$OUT" | grep -c '\.log$') not (32-bit only calls: OUT/*.log)"
