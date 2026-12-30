#!/bin/bash
# tls_openssl.sh ROOT: tls_openssl.c (libssl through this Mac's TLS) as 32-bit programs, and as 32-bit and 64-bit ones on Leopard. ROOT has Xcode 3. Needs the network
B="$(cd "${1:?the folder with the subsystems}" && pwd)"; H="$(cd "$(dirname "$0")" && pwd)"; T=$(mktemp -d); trap 'rm -rf "$T"' EXIT; export OAH_NO_ALERT=1 OAH_NO_SETTINGS=1; bad=0
for x in "0 ppc" "1 ppc" "1 ppc64"; do set -- $x
  "$B/behistun-dev" gcc -w -arch $2 -o "$T/t" "$H/tls_openssl.c" -lssl -lcrypto 2>"$T/e" || { cat "$T/e"; exit 1; }
  echo "== $2, OAH_USE_LEOPARD=$1"; OAH_USE_LEOPARD=$1 perl -e 'alarm 90; exec @ARGV' "$B/behistun" "$T/t" www.apple.com 2>"$T/e" || { bad=1; tail -5 "$T/e"; }; done; exit $bad
