#!/bin/bash
# tools/tz/build.sh TZDATA_DIR ICU40_SRC ICU40_BUILD [VERSION]
#
# Rebuilds tools/tz/zoneinfo.res: the time zone rules PowerPC programs see through ICU 4.0
# (CFTimeZone, NSTimeZone, CFDateFormatter). Snow Leopard's icudt40b.dat carries tzdata 2008c;
# ICU reads a loose usr/share/icu/icudt40b/zoneinfo.res in preference to the one inside the
# .dat, and install.sh puts this file there. (libc's localtime already uses the host's TZif files.)
#
#   TZDATA_DIR   an extracted tzdataYYYYx.tar.gz (https://data.iana.org/time-zones/)
#   ICU40_SRC    ICU's icu-release-4-0 tag: source/ with data/misc/zoneinfo.txt
#   ICU40_BUILD  an ICU 4.0 build with bin/genrb and bin/icuswap, e.g.
#                  CFLAGS="-O1 -w -std=gnu89" CXXFLAGS="-O1 -w -std=gnu++98" ICU40_SRC/source/configure \
#                    --disable-extras --disable-icuio --disable-layout --disable-tests --disable-samples \
#                    --enable-static --disable-shared
#                  mkdir -p lib bin stubdata
#                  make -C stubdata; make -C common; make -C i18n; make -C tools/toolutil
#                  make -C tools/genrb; make -C tools/icuswap
set -e
TZ_SRC="$1"; ICU_SRC="$2"; ICU_BUILD="$3"
[ -d "$TZ_SRC" ] && [ -d "$ICU_SRC" ] && [ -x "$ICU_BUILD/bin/genrb" ] || {
  sed -n '2,18p' "$0"; exit 1; }
V="${4:-$(cat "$TZ_SRC/version")}"
HERE="$(cd "$(dirname "$0")" && pwd)"
W="$(mktemp -d /tmp/bhtz.XXXXXX)"
trap 'rm -rf "$W"' EXIT
# The rearguard form has no negative DST (Europe/Dublin), which ICU 4.0's rules cannot express.
mkdir "$W/rear"
for f in africa antarctica asia australasia europe northamerica southamerica etcetera backward; do
  awk -v DATAFORM=rearguard -f "$TZ_SRC/ziguard.awk" "$TZ_SRC/$f" > "$W/rear/$f"
done
zic -b fat -d "$W/zi" "$W"/rear/*
python3 "$HERE/mkzoneinfo.py" "$W/zi" "$TZ_SRC" "$ICU_SRC/source/data/misc/zoneinfo.txt" "$V" > "$W/zoneinfo.txt"
mkdir "$W/out"
"$ICU_BUILD/bin/genrb" -q -d "$W/out" "$W/zoneinfo.txt"
"$ICU_BUILD/bin/icuswap" -tb "$W/out/zoneinfo.res" "$HERE/zoneinfo.res" 2>/dev/null   # big-endian, like icudt40b
echo "tools/tz/zoneinfo.res: tzdata $V"
