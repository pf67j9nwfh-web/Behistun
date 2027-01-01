#!/bin/sh
# see bbnet_levels.c
cd "$(dirname "$0")/../../translator/src" && T=$(mktemp -d) || exit 1
sed -n '/^int net_level_of(/,/^}/p;/^int net_where(/,/^}/p' sys.c > "$T/net_where.inc"
{ cat bbnet.c; cat ../../tests/classic/bbnet_levels.c; } > "$T/t.c"
clang -w -I. -I"$T" -o "$T/t" "$T/t.c" || exit 1
me=$(ipconfig getifaddr "$(route -n get default | awk '/interface:/{print $2}')")
for m in all local mac none; do printf '%-6s' $m; CLASSIC_NETWORK=$m "$T/t" "$me" "$1"; done; rm -r "$T"
