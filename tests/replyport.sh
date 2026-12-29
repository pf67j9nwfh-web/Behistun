#!/bin/bash
# replyport.sh [ppcx] [root]: PowerPC programs under macOS's enforced Mach rules (EXC_GUARD KOBJECT_REPLY_PORT_SEMANTICS,
# wrong port releases, arrays of ports). macOS applies them to every program when AMFI is turned off (boot argument
# amfi_get_out_of_my_way=1), and to one with the platform-restrictions entitlement: a copy of ppcx gets it, and each
# test's output has to be the same with and without. Programs with windows end there all the same: the entitlement also
# forbids sending the task port, which AMFI turned off doesn't.
HERE="$(cd "$(dirname "$0")" && pwd)"; P=${1:-$HERE/../translator/build/ppcx}; T=$(mktemp -d) || exit 1; trap 'rm -rf "$T"' EXIT
export PPCX_ROOT=${2:-/Library/Behistun} OAH_GTB=1
cat > "$T/e.plist" <<'X'
<?xml version="1.0" encoding="UTF-8"?><plist version="1.0"><dict><key>com.apple.security.hardened-process.platform-restrictions-string</key><string>2</string></dict></plist>
X
cp "$P" "$T/plain" && cp "$P" "$T/strict" && codesign -f -s - --entitlements "$T/e.plist" "$T/strict" 2>/dev/null || exit 1
for t in iokq usbq secq cdq; do
  for b in plain strict; do (perl -e 'alarm 40; exec @ARGV' "$T/$b" "$HERE/ppc/$t" > "$T/$t.$b" 2>/dev/null; echo "exit $?" >> "$T/$t.$b") & done
done; wait
r=0
for t in iokq usbq secq cdq; do
  # (hid manager open: its error varies between copies of ppcx, as macOS's permissions go by the program)
  if tail -1 "$T/$t.plain" | grep -q "exit 0" && diff <(sed 's/open -*[0-9]*/open/' "$T/$t.plain") <(sed 's/open -*[0-9]*/open/' "$T/$t.strict"); then echo "ok $t"; else echo "FAILED $t"; r=1; fi
done
exit $r
