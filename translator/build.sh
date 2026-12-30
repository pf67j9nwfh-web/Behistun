#!/bin/bash
# build.sh - build ppcx and, from the same sources, ppcx64 for 64-bit PowerPC programs (arm64, native) on this Mac with
# the Command Line Tools.
set -e
cd "$(dirname "$0")"
mkdir -p build
for out in ppcx ppcx64; do   # (at the same time)
clang -arch arm64 -mmacosx-version-min=11.0 -O2 -g -std=gnu11 -Wall -Wno-deprecated-declarations -fobjc-arc $([ $out = ppcx ] || echo -DPPCX64) -c src/ica.m -o build/$out-ica.o   # (the one file with ARC)
clang -arch arm64 -mmacosx-version-min=11.0 -O2 -g -std=gnu11 -ffp-model=strict -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare -F"$(xcrun --show-sdk-path)/System/Library/Frameworks/OpenDirectory.framework/Frameworks" \
  -framework CoreFoundation -framework CoreGraphics -framework IOSurface -framework Security -framework IOKit -framework SystemConfiguration -framework CoreText -framework OpenGL -framework AudioUnit -framework CoreAudio -framework AudioToolbox -framework CoreMIDI -framework OpenDirectory -framework CoreServices -framework ApplicationServices -framework Carbon -lobjc -lffi $([ $out = ppcx ] || echo -DPPCX64) -o build/$out src/main.c src/mem.c src/loader.c src/cpu.c src/altivec.c src/sys.c src/mach.c src/ionote.c src/ff.c src/pad.c src/commpage.c src/sem.c src/thread.c src/hle.c src/attr.c src/bridge.c src/guest.c src/cgs.c src/appkit.c src/aen.c src/gl.c src/glmetal.c src/arbfix.c src/au.c src/cvl.c src/snd.c src/midi.c src/gexc.c src/fse.c src/proc.c src/clip.c src/nbroker.c src/unote.c src/ls.c src/ctime.c src/dns.c src/prof.c src/sig.c src/jit.c src/bluebox.c src/bbnet.c src/bbtls.c src/speech.c src/uti.c src/svc.c src/tls.c src/hidold.c src/scsi.c src/dnd.c src/fontwatch.c src/fontcache.c src/e2e.c src/sr.c src/tap.c src/textin.c src/dsapi.c src/ax.c src/media.c src/iosurf.c src/nmenu.c build/$out-ica.o src/srhost.m -framework Foundation -sectcreate __TEXT __info_plist src/ppcx-Info.plist &
[ $out = ppcx ] && P1=$! || P2=$!
done
wait $P1; wait $P2
echo "built translator/build/ppcx and ppcx64"
