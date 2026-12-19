#!/bin/bash
# Export from Snow Leopard.command - double-click on a Mac running Mac OS X 10.6 Snow Leopard: makes
# Behistun-SL-export.tar.gz on its Desktop (export_from_sl.sh), for Behistun Setup on the Apple silicon Mac.
cd "$(dirname "$0")" || exit 1
clear
echo "Behistun - Snow Leopard export"
echo "=============================="
echo "This copies the Snow Leopard files Behistun needs into Behistun-SL-export.tar.gz on your Desktop."
echo "It takes 5-15 minutes. Nothing on this Mac is changed."
echo
if ./export_from_sl.sh; then
  echo
  echo "Copy Behistun-SL-export.tar.gz from the Desktop to your Apple silicon Mac and choose it in"
  echo "Behistun Setup (the Snow Leopard step)."
fi
echo
read -r -p "Press Return to close this window. " a
