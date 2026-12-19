#!/bin/bash
# Export from Leopard.command - double-click on a Mac running Mac OS X 10.5 Leopard: makes
# Behistun-Leopard-ProKit.zip on its Desktop (export_from_leopard.sh), for Behistun Setup's iDVD Support step.
cd "$(dirname "$0")" || exit 1
clear
echo "Behistun - Leopard ProKit export (iDVD support)"
echo "==============================================="
echo "This copies the PowerPC ProKit that iDVD needs into Behistun-Leopard-ProKit.zip on your Desktop."
echo "It takes less than a minute. Nothing on this Mac is changed."
echo
if bash ./export_from_leopard.sh; then
  echo
  echo "Copy Behistun-Leopard-ProKit.zip from the Desktop to your Apple silicon Mac and choose it in"
  echo "Behistun Setup (the iDVD Support step)."
fi
echo
read -p "Press Return to close this window. " a
