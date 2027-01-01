#!/bin/bash
# names.sh [SUBSYSTEM ROOT, /Library/Behistun]: a blocked server name (OAH_BLOCKED_NAMES, App Settings > Block server
# names) is found by none of the ways to look one up (nameq.m), another name by all of them, in every subsystem there is.
# PPCX, PPCX64, X86X: other translators than the installed ones. Needs the Internet.
R=${1:-/Library/Behistun}; H=$(cd "$(dirname "$0")" && pwd); T=$(mktemp -d); bad=0
export OAH_GTB=1 OAH_BLOCKED_NAMES="127.0.0.1   WWW.example.com, 10.0.0.1 iana.org. localhost"
run() { n=$1; shift; perl -e 'alarm 100; exec @ARGV' "$@" "$H/nameq" www.example.com www.example.org localhost > "$T/$n" 2> "$T/$n.err" & }
[ -d "$R/System/Library" ] && run "32-bit PowerPC" "${PPCX:-$R/ppcx}" --root "$R"
[ -d "$R/Leopard/System" ] && run "32-bit on Leopard" "${PPCX:-$R/ppcx}" --root "$R/Leopard" && run "64-bit PowerPC" "${PPCX64:-$R/Leopard/ppcx64}" --root "$R/Leopard"
if [ -d "$R/Mojave/System" ]; then for a in 32 64; do run "$a-bit Intel" env X86X_ARCH=$a X86X_ROOT="$R/Mojave" "${X86X:-$R/native/x86x}"; done; fi
wait
# (Mojave only says whether there is a way to the Internet; a web server or a DNS entry for localhost isn't expected)
for f in "$T"/*[!r]; do
  case "$f" in *Intel) x='^Reachability';; *) x='^$';; esac
  w=$(grep -v "$x" "$f" | awk '/^ /{next} $NF=="slow"{print} /www.example.com/&&!/not found/{print} /www.example.org/&&/not found/{print} /^(getaddrinfo|gethostbyname) .*localhost/&&/not found/{print}')
  k=$(grep -c "www.example.*found" "$f")
  if [ -z "$w" ] && [ "$k" = 20 ]; then echo "ok $(basename "$f")"; else bad=1; echo "FAILED $(basename "$f") ($k of 20 answers)"; echo "$w"; head -3 "$f.err"; fi
done
rm -r "$T"; exit $bad
