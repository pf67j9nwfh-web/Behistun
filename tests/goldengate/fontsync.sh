#!/bin/bash
# fontsync.sh: fonts_from_mac (translator/src/fontcache.c) on made-up folders. Never touches this Mac's own.
set -e
R="$(cd "$(dirname "$0")/../.." && pwd)"; T="$(mktemp -d)"; trap 'rm -rf "$T"' EXIT; bad=0
printf '#include <stdio.h>\nint fonts_from_mac(const char *, const char *, int);\nint main(int c, char **v) { (void)c; printf("%%d\\n", fonts_from_mac(v[1], v[2], 3)); return 0; }\n' > "$T/m.c"
cc -Wall -Wextra -o "$T/sync" "$T/m.c" "$R/translator/src/fontcache.c"
ok() { if [ "$2" = "$3" ]; then echo "ok    $1"; else echo "FAIL  $1: $2, not $3"; bad=1; fi; }
S="$T/src"; D="$T/dst"; mkdir -p "$S/Microsoft" "$S/empty" "$D"
echo new > "$S/Calibri.ttf"; echo old > "$D/Calibri.ttf"; echo c > "$S/Microsoft/Cambria.TTF"; echo t > "$S/fonts.dir"
: > "$S/Microsoft/Modern No. 20"; echo r > "$S/Microsoft/Modern No. 20/..namedfork/rsrc"; : > "$S/Microsoft/no font"
ln -s "$S/Calibri.ttf" "$S/link.ttf"; echo h > "$S/.hidden.ttf"
ok "copied" "$("$T/sync" "$S" "$D")" 2
ok "what is there" "$(cd "$D"; find . | sort | tr '\n' ' ')" ". ./Calibri.ttf ./Microsoft ./Microsoft/Cambria.TTF ./Microsoft/Modern No. 20 "
ok "a font already there stays" "$(cat "$D/Calibri.ttf")" old
ok "the resource fork came along" "$(cat "$D/Microsoft/Modern No. 20/..namedfork/rsrc")" r
ok "nothing the second time" "$("$T/sync" "$S" "$D")" 0
ok "no such folder" "$("$T/sync" "$T/none" "$D")" 0
exit $bad
