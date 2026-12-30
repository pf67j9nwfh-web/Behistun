#!/bin/bash
# use.sh ROOT APPS [LEOPARD]: uses PPC Menu Bar Only's and Dynamic's menus (APPS: build.sh's folder) with real mouse events: a click and a click on an
# item, press-drag-release, Show in Dock and Hide from Dock. It takes the pointer for half a minute; the display must be on and unlocked
R="$(cd "${1:?root}" && pwd)"; A="$(cd "${2:?the test apps}" && pwd)"; L=~/Library/Logs/PPCMenuTest.log; T=$(mktemp -d); P=; bad=0; trap 'kill $P 2>/dev/null; rm -rf "$T"' EXIT
export OAH_NO_SETTINGS=1 OAH_NO_ALERT=1 PPCX_MB_LOG=1 OAH_USE_LEOPARD="${3:-0}"
cat > "$T/m.c" <<'C'
#include <ApplicationServices/ApplicationServices.h>
static void ev(int t,double x,double y){CGEventRef e=CGEventCreateMouseEvent(0,t,CGPointMake(x,y),0);CGEventSetFlags(e,0);CGEventSetIntegerValueField(e,kCGMouseEventClickState,1);CGEventPost(kCGHIDEventTap,e);CFRelease(e);usleep(40000);}
static void to(int t,double x,double y){CGPoint s=CGEventGetLocation(CGEventCreate(0));for(int j=1;j<=20;j++)ev(t,s.x+(x-s.x)*j/20,s.y+(y-s.y)*j/20);for(int j=0;j<8;j++)ev(t,x+j%2,y);usleep(200000);}
int main(int c,char**v){double x=atof(v[2]),y=atof(v[3]);if(*v[1]=='d'){to(5,x,14);ev(1,x,14);usleep(700000);to(6,x+16,y);ev(2,x+16,y);}else{to(5,x,14);ev(1,x,14);ev(2,x,14);usleep(900000);to(5,x+16,y);ev(1,x+16,y);usleep(60000);ev(2,x+16,y);}usleep(1200000);}
C
clang -w -o "$T/m" "$T/m.c" -framework ApplicationServices || exit 1; : > $L
for a in "Bar Only" Dynamic; do "$R/behistun" "$A/PPC Menu $a.app" > "$T/$a" 2>&1 < /dev/null & P="$P $!"; done; sleep 14
at() { grep "the guest's is at" "$T/$1" | tail -1 | sed 's/.* at \([0-9]*\),.*/\1/'; }
use() { x=$(at "$2"); [ -n "$x" ] || { echo "BAD no item: $2"; bad=1; return; }; n=$(grep -c "$2 action $4" $L); "$T/m" $1 $((x+30)) $((30+$3)); [ $(grep -c "$2 action $4" $L) -gt $n ] && echo "ok  $5" || { echo "BAD $5"; bad=1; }; }
use c "Bar Only" 13 hello "an item clicked"; use d "Bar Only" 13 hello "press, drag, release"; use c "Bar Only" 32 open-window "a window"
use c Dynamic 70 "toggle-dock err=0 inDock=1" "Show in Dock"; use c Dynamic 70 "toggle-dock err=0 inDock=0" "Hide from Dock"; use c Dynamic 32 open-window "a window, not in the Dock"
use c "Bar Only" 62 quit "Quit"; exit $bad
