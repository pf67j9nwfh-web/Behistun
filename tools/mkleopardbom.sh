#!/bin/bash
# mkleopardbom.sh LEOPARD-ROOT: what the Leopard Export Kit copies for the 64-bit subsystem (import/leopard/*.bom.gz), from
# an import of the install disc (/Library/Behistun/Leopard). Again when import_leopard.sh keeps other files.
set -e
cd "$(dirname "$0")/../import/leopard"; T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
for d in usr Library System/Library; do
  # without what a Mac's owner changes: settings, parental controls, logs, updates
  mkbom "$1/$d" "$T/all"
  lsbom "$T/all" | grep -vE '^\./(Preferences|Logs|Updates|Application Support/Apple/ParentalControls)([/	]|$)' > "$T/list"
  rm -f "$T/bom"; mkbom -i "$T/list" "$T/bom"; gzip -9nc "$T/bom" > "$(echo "$d" | tr / _).bom.gz"
done
ls -l *.bom.gz
