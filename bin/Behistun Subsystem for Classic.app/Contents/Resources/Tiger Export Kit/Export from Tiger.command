#!/bin/sh
# Export from Tiger.command - part of Behistun Subsystem for Classic. Double-click it on a PowerPC Mac that runs Mac OS X 10.4 Tiger (any version).
# Makes "Classic Tiger Export.cpgz" on its Desktop, for Classic Setup.
PATH=/usr/bin:/bin:/usr/sbin:/sbin; export PATH
O="$HOME/Desktop/Classic Tiger Export.cpgz"
clear
echo "Behistun Subsystem for Classic - Tiger Export"
echo "========================"
echo "This copies Classic and the parts of Tiger it runs on into \"Classic Tiger Export.cpgz\" on your Desktop."
echo "It takes about ten minutes. Nothing on this Mac will be modified."; rm -f "$O"
echo
end() { echo; echo "$*"; echo; echo "You can close this window now."; exit; }
case "`sw_vers -productVersion`" in 10.4|10.4.*) ;; *) end "Sorry, this Mac runs Mac OS X `sw_vers -productVersion`. The export needs Mac OS X 10.4 Tiger." ;; esac
[ "`uname -p`" = powerpc ] || end "Sorry, this is an Intel Mac. Tiger for Intel Macs doesn't have Classic."
sh "`dirname "$0"`/classic-tiger" export / "$O" | { while read l; do case "$l" in PROGRESS*) printf . ;; ERROR*) end "Sorry. ${l#ERROR }" ;; esac; done; }
[ -s "$O" ] || exit
end "Done. Copy \"Classic Tiger Export.cpgz\" from the Desktop to the Mac with Behistun and choose it in Classic Setup."
