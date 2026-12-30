#!/bin/sh
# Build the PowerPC parts of the Classic add-on, on Mac OS X 10.6 with Xcode 3 and its 10.4u SDK:  sh build-ppc.sh  ->  ppc/
set -e
cd "`dirname "$0"`"; mkdir -p ppc
PPC="gcc-4.0 -w -arch ppc -mmacosx-version-min=10.4 -isysroot /Developer/SDKs/MacOSX10.4u.sdk"
$PPC -O1 -std=gnu99 -dynamiclib -o ppc/bhost.dylib src/bhost.c src/desktop.c -framework CoreServices -framework IOKit -Wl,-seg1addr,0x5d000000 &
$PPC -O1 -dynamiclib -o ppc/tbeshim.dylib src/tbeshim.c -framework SystemConfiguration -framework Carbon -framework ApplicationServices -framework IOKit -framework CoreAudio -framework OpenGL -Wl,-seg1addr,0x5c000000 &
$PPC -Os -o ppc/pstopdf src/pstopdf.c -framework ApplicationServices &
$PPC -O1 -dynamiclib -o ppc/classicpane.dylib src/classicpane.m -framework Carbon -framework Cocoa &
$PPC -O1 -dynamiclib -o ppc/startup.dylib src/startup.c -framework Carbon &
wait; ls -l ppc
