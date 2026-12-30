#!/bin/bash
# xcode.sh [ROOT [--32]]: Xcode 3 in the 64-bit subsystem, or in the 32-bit one (import/leopard64/import_xcode.sh): its compilers for four architectures,
# garbage collection, gdb, saving over a file with extended attributes, scripts of the subsystem's own interpreters.
R="$(cd "${1:-/Library/Behistun}" && pwd)"; O="${2:---64}"; S="$(cd "$(dirname "$0")" && pwd)"; T=$(mktemp -d /tmp/xct.XXXXXX); trap 'rm -rf "$T"' EXIT
cd "$T" || exit 1; printf '#!/bin/bash\nexec "%s" %s "$@"\n' "$R/behistun-dev" "$O" > dev; chmod +x dev; D="$T/dev"; export OAH_NO_SETTINGS=1 OAH_NO_ALERT=1; ok=0; bad=0
t() { local want="$1" n="$2" got; shift 2; got=$("$@" 2>&1 </dev/null | grep -av '^ppcx:'); if grep -qE -- "$want" <<< "$got"; then ok=$((ok+1)); else bad=$((bad+1)); echo "BAD $n: want /$want/ got: $(tail -3 <<< "$got")"; fi; }
cat > a.c <<'X'
#include <stdio.h>
static int fib(int n) { return n < 2 ? n : fib(n - 1) + fib(n - 2); }
int main(void) { printf("%d-bit fib %d\n", (int)sizeof(void *) * 8, fib(20)); return 0; }
X
cat > g.m <<'X'
#import <Foundation/Foundation.h>
static int gone; static id keep[100];
@interface T : NSObject { char b[1000]; } @end
@implementation T - (void)finalize { gone++; [super finalize]; } @end
int main(void) { int i; for (i = 0; i < 20000; i++) { id t = [T new]; if (i % 200 == 0) keep[i / 200] = [[NSString alloc] initWithFormat:@"%d %@", i, [t class]]; }
  [[NSGarbageCollector defaultCollector] collectExhaustively]; usleep(300000);
  printf("collecting %d, freed most %d, kept %s\n", [[NSGarbageCollector defaultCollector] isEnabled], gone > 15000, [keep[99] UTF8String]); return 0; }
X
for c in gcc-4.0 gcc-4.2 llvm-gcc-4.2; do
  t "" "$c" "$D" $c -arch ppc -arch ppc64 -arch i386 -arch x86_64 -mmacosx-version-min=10.5 -O2 -o a.$c a.c
  t "ppc7400 ppc64 i386 x86_64" "$c slices" "$D" lipo -info a.$c
  [ -d "$R/Leopard/System" ] && B=64 || B=32; t "^$B-bit fib 6765" "$c ppc${B#32}" "$R/behistun" ./a.$c
  "$D" lipo a.$c -thin x86_64 -output x.$c && t "^64-bit fib 6765" "$c x86_64" ./x.$c; done
RUN="ppc ppc64"; V="^1.8.6"; [ "$O" = --32 ] && { V="^1.8.7"; RUN=ppc; }
for a in $RUN; do
  t "" "debug $a" "$D" gcc -arch $a -g -mmacosx-version-min=10.5 -o d.$a a.c; t "^32-bit fib|^64-bit fib" "run $a" "$D" ./d.$a
  printf 'break fib if n == 3\nrun\nbt 2\nfinish\nkill\n' > gd; t "fib \(n=3\)" "gdb $a" "$D" gdb -batch -x gd ./d.$a
  t "" "GC $a" "$D" gcc -w -arch $a -fobjc-gc-only -mmacosx-version-min=10.5 -framework Foundation -o g.$a g.m
  t "collecting 1, freed most 1, kept 19800 T" "GC run $a" "$D" ./g.$a
  t "" "fsreplace $a" "$D" gcc -w -arch $a -mmacosx-version-min=10.5 -framework CoreServices -o f.$a "$S/fsreplace.c"
  t "^4\$" "saves with an extended attribute $a" bash -c "'$D' ./f.$a | grep -c 'err 0, now .new text'"
done
printf '#!/usr/bin/ruby\nputs RUBY_VERSION\n' > r; printf '#!/usr/bin/env python\nimport sys; print(sys.version[:3])\n' > p; chmod +x r p
t "$V" ruby "$D" ./r; t "^2.5" python "$D" ./p
echo "$ok ok, $bad bad"; [ $bad = 0 ]
