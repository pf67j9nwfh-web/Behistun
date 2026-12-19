#!/bin/bash
# fix_fwlinks.sh ROOT: give every framework in the Snow Leopard tree the links a framework has
# (Versions/Current -> the one version, and Resources / Headers / Frameworks / its binary -> through
# Versions/Current) when it lacks them. The manifest carries files, not these links, and some
# frameworks were left with only Versions/A: Quartz's nested QuickLookUI, PDFKit, ImageKit,
# QuartzComposer, QuartzFilters, WebKit's WebCore, IMCore, InstantMessage. 10.6's CFBundle then made
# no bundle of them (their resources were never found: an Open dialog's preview said "Can't load
# Display Bundles"). Existing links and files are left alone. Prints what it adds.
ROOT=${1:?usage: fix_fwlinks.sh ROOT}
n=0
while IFS= read -r -d '' fw; do
  [ -d "$fw/Versions" ] || continue
  if [ ! -e "$fw/Versions/Current" ] && [ ! -L "$fw/Versions/Current" ]; then
    vs=$(cd "$fw/Versions" && for v in *; do [ -d "$v" ] && [ ! -L "$v" ] && echo "$v"; done)
    [ "$(printf '%s\n' "$vs" | grep -c .)" = 1 ] || continue      # only an unambiguous single version
    ln -s "$vs" "$fw/Versions/Current" && echo "link $fw/Versions/Current -> $vs" && n=$((n + 1))
  fi
  cur="$fw/Versions/Current"
  [ -d "$cur" ] || continue
  name=$(basename "$fw" .framework)
  for item in Resources Headers PrivateHeaders Frameworks Libraries "$name"; do
    [ -e "$cur/$item" ] || continue
    if [ ! -e "$fw/$item" ] && [ ! -L "$fw/$item" ]; then
      ln -s "Versions/Current/$item" "$fw/$item" && echo "link $fw/$item" && n=$((n + 1))
    fi
  done
done < <(find "$ROOT/System/Library/Frameworks" "$ROOT/System/Library/PrivateFrameworks" -type d -name '*.framework' -print0 2>/dev/null)
echo "fix_fwlinks: $n link(s) added"
