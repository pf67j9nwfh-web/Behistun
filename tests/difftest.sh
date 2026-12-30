#!/bin/bash
# difftest.sh [test ...]: run the PowerPC differential tests in tests/ppc under ppcx and compare with
# Snow Leopard's own (Rosetta 1) output (<test>.sl.txt, made with "arch -ppc ./<test> > <test>.sl.txt" on 10.6).
# Lines matching a regex in <test>.allow (expected platform differences) are ignored.
# Each test runs in guest-toolbox mode (as the apps do) with a 60 s limit (DIFFTEST_TIMEOUT=seconds: another); output in /tmp/ppcdiff/.
cd "$(dirname "$0")/ppc" || exit 1
mkdir -p /tmp/ppcdiff
Q=/tmp/ppcdiff/quiet   # no crash dialogs of macOS (without a compiler: as before); moved into place whole, for runs side by side
[ $Q -nt ../quiet.c ] || { cc -O2 -o $Q.$$ ../quiet.c 2>/dev/null && mv -f $Q.$$ $Q; } || Q=env
tests=("$@")
[ ${#tests[@]} -eq 0 ] && for f in *.sl.txt; do tests+=("${f%.sl.txt}"); done
pass=0; fail=0
for t in "${tests[@]}"; do
  [ -x "$t" ] || { echo "?? $t: no binary"; continue; }
  OAH_GTB=1 $Q perl -e "alarm ${DIFFTEST_TIMEOUT:-60}; exec @ARGV" "${BEHISTUN:-/Library/Behistun/behistun}" "$PWD/$t" > /tmp/ppcdiff/$t.mj.txt 2> /tmp/ppcdiff/$t.err
  rc=$?
  # <test>.allow, and <test>.allow.<machine> for this kind of host only (arm64: its float and
  # vector edge cases); <test>.allow.ppcx when BEHISTUN is ppcx itself (translator/build/ppcx)
  # (also for /Library/Behistun/behistun where it runs ppcx: the Golden Gate install - isa_edge, sig_basic and
  # sys_misc failed there for differences .allow.ppcx already lists)
  extra=; { [ "$(basename "${BEHISTUN:-behistun}")" = ppcx ] || [ -x "$(dirname "${BEHISTUN:-/Library/Behistun/behistun}")/ppcx" ]; } && extra="$t.allow.ppcx"
  # (comment lines - "#" first - are not patterns: vec_jit.allow.arm64's explanation has an unbalanced "(",
  # and grep refused the whole file, so nothing was filtered)
  cat "$t.allow" "$t.allow.$(uname -m)" $extra 2>/dev/null | grep -v '^#' > /tmp/ppcdiff/$t.allow
  if [ -s /tmp/ppcdiff/$t.allow ]; then
    grep -v -E -f /tmp/ppcdiff/$t.allow "$t.sl.txt" > /tmp/ppcdiff/$t.a; grep -v -E -f /tmp/ppcdiff/$t.allow /tmp/ppcdiff/$t.mj.txt > /tmp/ppcdiff/$t.b
  else cp "$t.sl.txt" /tmp/ppcdiff/$t.a; cp /tmp/ppcdiff/$t.mj.txt /tmp/ppcdiff/$t.b; fi
  if diff -u /tmp/ppcdiff/$t.a /tmp/ppcdiff/$t.b > /tmp/ppcdiff/$t.diff && [ $rc -eq 0 ]; then
    echo "PASS $t"; pass=$((pass+1))
  else
    echo "FAIL $t (rc $rc)"; fail=$((fail+1)); grep '^[-+][^-+]' /tmp/ppcdiff/$t.diff | head -20 | sed 's/^/     /'
  fi
done
echo "$pass passed, $fail failed"
