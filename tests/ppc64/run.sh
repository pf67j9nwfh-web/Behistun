#!/bin/bash
# run.sh DIR [test ...]: the programs build.sh made, under ppcx64 on Leopard's files, compared with tests/ppc's
# Snow Leopard output. PPCX64=ppcx64 to use, ROOT=Leopard's files; the output goes to /tmp/ppc64diff.
S="$(cd "$(dirname "$0")/../ppc" && pwd)"; cd "$1" || exit 1; shift; export S
export ROOT="${ROOT:-/Library/Behistun/Leopard}"; export P="${PPCX64:-$ROOT/ppcx64}"; export O=/tmp/ppc64diff; mkdir -p $O
export Q=$O/quiet; cc -O2 -o $Q "$S/../quiet.c" 2>/dev/null || Q=env   # no crash dialogs of macOS (without a compiler: as before)
one() { t=$1; [ -x "$t" ] || { echo "?? $t"; return; }
  OAH_GTB=1 $Q perl -e 'alarm 20; exec @ARGV' "$P" --root "$ROOT" "$PWD/$t" > $O/$t.txt 2> $O/$t.err < /dev/null; rc=$?
  cat $S/$t.allow $S/$t.allow.arm64 $S/$t.allow.ppcx 2>/dev/null | grep -v '^#' > $O/$t.al; [ -s $O/$t.al ] || echo '@@@@' > $O/$t.al
  if [ ! -f $S/$t.sl.txt ]; then echo "ran  $t (rc $rc)"
  elif diff <(grep -vEf $O/$t.al $S/$t.sl.txt) <(grep -vEf $O/$t.al $O/$t.txt) > $O/$t.diff && [ $rc = 0 ]; then echo "PASS $t"; else echo "FAIL $t (rc $rc, $(grep -c '^[<>]' $O/$t.diff) lines)"; fi; }
export -f one
[ $# = 0 ] && set -- $(ls | grep -v '\.\|^64')
printf '%s\n' "$@" | xargs -P4 -I% bash -c 'one %' | sort | tee $O/summary; echo "$(grep -c ^PASS $O/summary) passed, $(grep -c ^FAIL $O/summary) failed"
# the code generator and the interpreter must agree on every 64-bit instruction
if [ -x isa64 ]; then for j in 0 1; do PPCX_JIT=$j perl -e 'alarm 60; exec @ARGV' "$P" --root "$ROOT" "$PWD/isa64" v > $O/isa64.$j 2>/dev/null; done
  [ -s $O/isa64.0 ] && cmp $O/isa64.0 $O/isa64.1 && echo "isa64: $(wc -l < $O/isa64.0 | tr -d ' ') results the same in both"; fi
# more than 4 GB: as it comes, and with nearly all data above 4 GB (where an address cut to 32 bits faults)
for t in 64highq 64gcq; do [ -x $t ] || continue; for v in PPCX_HIMIN=67108864 PPCX_HIGHTEST=1; do
  env $v perl -e 'alarm 120; exec @ARGV' "$P" --root "$ROOT" "$PWD/$t" > $O/$t.$v 2>&1 < /dev/null; grep -qx 'all ok' $O/$t.$v && echo "PASS $t $v" || echo "FAIL $t $v ($O/$t.$v)"; done; done
# threads and the garbage collector: a fault here comes up in some runs only, so there are several
if [ -x 64gcthr ]; then n=0; for i in 1 2 3 4 5 6 7 8; do for a in "64gcthr 5" "64gcthr 5 raw" 64gcreg; do perl -e 'alarm 60; exec @ARGV' "$P" --root "$ROOT" "$PWD/"$a > $O/gc.$i 2>&1 < /dev/null; grep -qx 'all ok' $O/gc.$i && n=$((n + 1)) || cp $O/gc.$i $O/gc.failed; done; done; echo "garbage collection and threads: $n of 24 ($O/gc.failed)"; fi
