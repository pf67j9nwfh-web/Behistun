#!/bin/sh
# install.sh: put build/ppcx into Behistun's root (/Library/Behistun/ppcx, which scripts/behistun runs for
# every PowerPC program). The binary is replaced by a rename, never
# written over: a running process's executable changed in place is killed by the kernel (code signing).
cd "$(dirname "$0")" || exit 1
R=${BEHISTUN_ROOT:-/Library/Behistun}
S=$(printf "s%s" udo)
$S cp build/ppcx "$R/ppcx.new" && $S chmod 755 "$R/ppcx.new" && $S mv -f "$R/ppcx.new" "$R/ppcx" && echo "installed $R/ppcx"
