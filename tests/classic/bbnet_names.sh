#!/bin/sh
# see bbnet_names.c
cd "$(dirname "$0")/../../translator/src" && T=$(mktemp -d) || exit 1
sed -n '/^int net_level_of(/,/^}/p;/^int net_where(/,/^}/p' sys.c > "$T/net_where.inc"
{ cat bbnet.c; cat ../../tests/classic/bbnet_names.c; } > "$T/t.c"
clang -w -I. -I"$T" -o "$T/t" "$T/t.c" || exit 1
me=$(ipconfig getifaddr "$(route -n get default | awk '/interface:/{print $2}')")
D="$T/Library/Application Support/Behistun/Settings"
mkdir -p "$D"
bad=0
# WHAT CODE [VARIABLE=VALUE]: the answer for www.example.com (0: found, 3: no such name); www.example.org is always found
try() {
    o=$(env -u OAH_BLOCKED_NAMES HOME="$T" ${3+"$3"} "$T/t" "$me" "$dns")
    case "$o" in
    "www.example.com: "*"code $2, "*"checksum ok"*"www.example.org: "*"code 0, "*"checksum ok"*) echo "ok $1" ;;
    *) echo "FAILED $1: $o"; bad=1 ;;
    esac
}
dns=${1:-1.1.1.1}
B=OAH_BLOCKED_NAMES
try "no file" 0
try "variable" 3 "$B=127.0.0.1 www.example.com"
printf 'OAH_X=1\n' > "$D/global.env"; try "file without it" 0
printf "$B=\n" > "$D/global.env"; try "empty value" 0
printf "$B=-\n" > "$D/global.env"; try "-" 0
printf "# x\n$B=a.example.com,www.example.com\nOAH_X=1\n" > "$D/global.env"; try "file" 3
try "another variable before the file" 0 "$B=a.example.com"
try "empty variable before the file" 0 "$B="
printf "$B=www.example.com" > "$D/global.env"; try "no line end" 3
printf "$B=www.example.com\n$B=a.example.com\n" > "$D/global.env"; try "last line wins" 0
printf "$B=www.example.com\n$B=\n" > "$D/global.env"; try "last line empty" 0
rm -r "$T"
exit $bad
