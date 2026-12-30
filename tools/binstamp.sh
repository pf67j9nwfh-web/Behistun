#!/bin/bash
# tools/binstamp.sh - keep track of which sources each prebuilt file in bin/ was built from.
#
# bin/ holds prebuilt binaries (built on the Golden Gate Mac; the savers' PowerPC parts on Snow Leopard),
# so a changed source with a forgotten rebuild would otherwise go into a package unnoticed.
# bin/SOURCES.sha1 records, for every artifact, a SHA-1 over its source files (names and contents).
#
#   tools/binstamp.sh --check            list artifacts whose sources changed since they were built (exit 1 if any)
#   tools/binstamp.sh --update NAME...   record the current sources for NAME (after rebuilding it)
#   tools/binstamp.sh --update-all       record all of them
set -e
R="$(cd "$(dirname "$0")/.." && pwd)"
ST="$R/bin/SOURCES.sha1"
ARTS="ppcx gl rlaunch libppcexec.dylib libjavashim.dylib Behistun_Launcher.app prefpanes savers versioncue behistun-kc hfs2hfsplus Behistun_Media.app Behistun_Panel.app ilmbplugins xcode3 Behistun Behistun_Subsystem_for_Classic.app expected.sha1"
srcdir() {
  case "$1" in
    ppcx) echo translator/src translator/build.sh ;;   # the native translator (translator/build.sh, then cp translator/build/ppcx{,64} bin/)
    gl) echo tools/build_metal_gl.sh third_party ;;   # bin/gl: gl4es and ANGLE (third_party/README.md)
    rlaunch) echo src/rlaunch ;;
    libppcexec.dylib) echo src/ppcexec ;;
    libjavashim.dylib) echo src/javashim ;;
    behistun-kc) echo src/kchelper ;;
    Behistun_Media.app) echo src/mediabridge ;;   # bin/Behistun Media.app (src/mediabridge/build.sh)
    Behistun_Panel.app) echo src/panel ;;         # bin/Behistun Panel.app (src/panel/build.sh)
    Behistun_Subsystem_for_Classic.app) echo classic ;;   # bin/Behistun Subsystem for Classic.app (classic/build-app.sh)
    ilmbplugins) echo src/ilmbplugins ;;   # bin/ilmbplugins: PowerPC, built on Snow Leopard (src/ilmbplugins/build.sh)
    hfs2hfsplus) echo src/hfs2hfsplus ;;
    Behistun_Launcher.app) echo src/launcher ;;
    Behistun) echo src/agentstart ;;   # bin/Behistun: never rebuilt (src/agentstart/Behistun.c)
    xcode3) echo src/xcode3 ;;   # bin/xcode3: commands for Xcode 3 in the 32-bit subsystem (src/xcode3/build.sh)
    prefpanes) echo src/prefpanes ;;
    savers) echo src/savers ;;
    versioncue) echo src/versioncue ;;
    expected.sha1) echo bridges scripts/mkgtb.sh ;;   # import/expected.sha1: the guest-toolbox overlay's checksums (tools/mkexpected.sh); an old one stops a new install
    *) echo "unknown artifact $1" >&2; exit 2 ;;
  esac
}
hashof() {
  local d; d="$(srcdir "$1")"
  # (not what Python and the Finder leave there: with bridges/__pycache__ the checksums looked out of date)
  (cd "$R" && find $d -type f ! -name .DS_Store ! -name '*.pyc' ! -path '*/__pycache__/*' | LC_ALL=C sort | while read -r f; do
     printf '%s %s\n' "$(shasum "$f" | cut -c1-40)" "$f"; done) | shasum | cut -c1-40
}
recorded() { [ -f "$ST" ] && awk -v a="$1" '$2==a{print $1}' "$ST"; }
put() {
  local a="$1" h; h="$(hashof "$a")"
  touch "$ST"; grep -v " $a\$" "$ST" > "$ST.tmp" || true
  echo "$h $a" >> "$ST.tmp"; LC_ALL=C sort -k2 "$ST.tmp" > "$ST"; rm -f "$ST.tmp"
  echo "recorded $a ($(srcdir "$a"))"
}
case "$1" in
  --check)
    bad=0
    for a in $ARTS; do
      if [ "$(recorded "$a")" != "$(hashof "$a")" ]; then
        echo "STALE: ${a//_/ } - $(srcdir "$a") changed since it was built"; bad=1
      fi
    done
    [ $bad = 0 ] && echo "bin/ is up to date with src/"
    exit $bad ;;
  --update) shift; for a in "$@"; do put "${a// /_}"; done ;;
  --update-all) for a in $ARTS; do put "$a"; done ;;
  *) sed -n '2,12p' "$0"; exit 2 ;;
esac
