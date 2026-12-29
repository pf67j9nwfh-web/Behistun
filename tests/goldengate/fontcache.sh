#!/bin/bash
# fontcache.sh [DIR]: translator/src/fontcache.c on made-up font databases, and on a copy of those in DIR (a folder with
# a fontregistry.user that Snow Leopard's font server left). Never touches this Mac's own.
set -e
R="$(cd "$(dirname "$0")/../.." && pwd)"; T="$(mktemp -d)"; trap 'rm -rf "$T"' EXIT; bad=0
printf '#include <stdlib.h>\nint fontcache_repair(const char *);\nint main(int c, char **v) { return c < 2 ? 9 : 1 + fontcache_repair(v[1]); }\n' > "$T/m.c"
cc -Wall -Wextra -o "$T/rep" "$T/m.c" "$R/translator/src/fontcache.c"
ok() { if [ "$2" = "$3" ]; then echo "ok    $1"; else echo "FAIL  $1: $2, not $3"; bad=1; fi; }
rep() { local rc=0; "$T/rep" "$1" || rc=$?; echo $((rc - 1)); }
new() { mkdir "$T/$1"; sqlite3 "$T/$1/fontregistry.user" "pragma page_size=2048; create table version_table(schema_version, content_version); insert into version_table values(8, $2);"; }
old() { new "$1" 14; printf '\0\0\0\0' | dd of="$T/$1/fontregistry.user" bs=1 seek=96 conv=notrunc 2>/dev/null; }   # (as SQLite 3.6 leaves it)
mkdir "$T/none"; ok "no database" "$(rep "$T/none")" 0
new mac 15; ok "macOS's stays" "$(rep "$T/mac")" 0; ok "  and is there" "$(sqlite3 "$T/mac/fontregistry.user" 'select content_version from version_table')" 15
new mac14 14; ok "macOS's with the same content version stays" "$(rep "$T/mac14")" 0
old sl; ok "Snow Leopard's goes" "$(rep "$T/sl")" 1; ok "  and is gone" "$([ -e "$T/sl/fontregistry.user" ] || echo gone)" gone
old used; exec 7<"$T/used/fontregistry.user"; ok "one in use stays" "$(rep "$T/used" 7<&-)" 0; exec 7<&-; ok "  and goes when it is not" "$(rep "$T/used")" 1
old link; mkdir "$T/link2"; ln -s ../link/fontregistry.user "$T/link2/"; ok "a link is left alone" "$(rep "$T/link2")" 0
if [ -n "$1" ]; then
  mkdir "$T/real"; cp "$1"/fontregistry.user* "$T/real/"; [ ! -f "$1/disabled.plist" ] || cp "$1/disabled.plist" "$T/real/"
  F="$T/real/fontregistry.user"
  mkdir "$T/before"; cp "$F"* "$T/before/"; echo "      before: $(sqlite3 "$T/before/fontregistry.user" 'pragma integrity_check' 2>&1 | head -1)"
  ok "a real one goes" "$(rep "$T/real")" 1
  # what macOS's font server does next: a new database at that path, in WAL mode, with the old -wal, -shm and -journal there
  sqlite3 "$F" 'pragma journal_mode=wal; create table version_table(a, b); insert into version_table values(8, 15);' >/dev/null
  ok "  a new one beside the leftovers is sound" "$(sqlite3 "$F" 'pragma integrity_check; select b from version_table' | tr '\n' ' ')" "ok 15 "
fi
exit $bad
