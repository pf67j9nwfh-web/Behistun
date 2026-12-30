#!/bin/bash
# Export for 64-Bit PowerPC.command - double-click on a Mac running Mac OS X 10.5 Leopard: makes
# Behistun-Leopard-export.tar.gz on its Desktop (export_leopard64.sh), for Behistun Setup on the Apple silicon Mac.
cd "$(dirname "$0")" || exit 1
clear
echo "Behistun - Leopard export for the 64-bit PowerPC subsystem"
echo "=========================================================="
echo "This copies the Leopard files Behistun needs into Behistun-Leopard-export.tar.gz on your Desktop."
echo "It takes 20-60 minutes on a Power Mac G5, less on an Intel Mac. Nothing on this Mac is changed."
echo
if bash ./export_leopard64.sh; then
  echo
  echo "Copy Behistun-Leopard-export.tar.gz from the Desktop to your Apple silicon Mac and choose it in"
  echo "Behistun Setup (64-bit PowerPC subsystem, the Leopard step)."
fi
echo
read -p "Press Return to close this window. " a
