#!/bin/bash
# wsmount.sh [wsmount binary]: NSWorkspace's mount notifications for disk images attached and detached while the
# PowerPC wsmount (wsmount.m, built on Snow Leopard: gcc -arch ppc -o wsmount wsmount.m -framework Cocoa) watches.
# Two cycles of one image, then one of another. Snow Leopard prints did-mount, will-unmount and did-unmount for
# each of the three. Run it in a GUI session; the images are made in /tmp the first time.
# (Before 0326892 and the start-up volume read, the second cycle and a freshly started agent went wrong.)
W=${1:-/tmp/wsmount}
cd /tmp
[ -f /tmp/wsm.dmg ] || hdiutil create -size 2m -fs HFS+ -volname WSMT -o /tmp/wsm.dmg >/dev/null 2>&1
[ -f /tmp/wsm2.dmg ] || hdiutil create -size 2m -fs HFS+ -volname WSMU -o /tmp/wsm2.dmg >/dev/null 2>&1
OAH_GTB=1 /Library/Behistun/behistun "$W" 50 > /tmp/wsmount.out 2>/dev/null &
sleep 8
for img in wsm wsm wsm2; do
  v=$(hdiutil attach "/tmp/$img.dmg" 2>/dev/null | awk -F'\t' '/Volumes/{print $NF}'); sleep 6
  [ -n "$v" ] && hdiutil detach "$v" >/dev/null 2>&1; sleep 6
done
wait
cat /tmp/wsmount.out
