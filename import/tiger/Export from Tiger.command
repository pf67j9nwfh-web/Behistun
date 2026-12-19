#!/bin/bash
# Export from Tiger.command - double-click on a PowerPC Mac running Mac OS X 10.4 Tiger or 10.5 Leopard:
# makes Behistun-Java-PPC.tar.gz on its Desktop (export_java_from_tiger.sh), for Behistun Setup's
# PowerPC Java step.
cd "$(dirname "$0")" || exit 1
clear
echo "Behistun - PowerPC Java export"
echo "=============================="
echo "This copies this Mac's PowerPC Java runtimes into Behistun-Java-PPC.tar.gz on your Desktop."
echo "Nothing on this Mac is changed."
echo
if bash ./export_java_from_tiger.sh; then
  echo
  echo "Copy Behistun-Java-PPC.tar.gz from the Desktop to your Apple silicon Mac and choose it in"
  echo "Behistun Setup (the PowerPC Java step)."
fi
echo
read -p "Press Return to close this window. " a
