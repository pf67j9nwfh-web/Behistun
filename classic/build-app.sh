#!/bin/sh
# Build Behistun Subsystem for Classic.app, on an Apple silicon Mac with the Command Line Tools:  sh build-app.sh [folder]  ->  Behistun Subsystem for Classic.app there
# (default: bin/ of this repository). The PowerPC parts in ppc/ come from build-ppc.sh, on Snow Leopard.
set -e
cd "`dirname "$0"`"; O=${1:-../bin}; P="$O/Behistun Subsystem for Classic.app"; R="$P/Contents/Resources"; V=`cat VERSION`
CC="clang -arch arm64 -mmacosx-version-min=11.0 -std=gnu99 -O2 -w"
rm -rf "$P"; mkdir -p "$P/Contents/MacOS" "$R"
$CC -o "$P/Contents/MacOS/Classic" app/Classic.m app/Setup.m app/Print.m -framework Cocoa -framework Carbon -framework Quartz
$CC -o "$R/ClassicDockProxy" app/ClassicDockProxy.m -framework Cocoa -framework Carbon
$CC -o "$R/gzfeed" app/gzfeed.c -lz
$CC -o "$R/tbepatch" app/tbepatch.c
cp -R "app/Tiger Export Kit" "$R/"; cp app/classic-tiger "$R/Tiger Export Kit/"
cp ppc/bhost.dylib ppc/tbeshim.dylib ppc/pstopdf ppc/classicpane.dylib ppc/startup.dylib "app/Classic Paper.ppd" app/classic-setup app/classic-tiger app/classic-os9 app/shim.conf LICENSE "$R/"
# the icon, as in src/launcher/build.sh: with Xcode, actool also makes the Liquid Glass one of macOS 26 and later
if xcrun --find actool >/dev/null 2>&1; then xcrun actool "$PWD/app/BehistunClassic.icon" --compile "`cd "$R"; pwd`" --platform macosx --minimum-deployment-target 11.0 --app-icon BehistunClassic --output-partial-info-plist "`mktemp`" >/dev/null
else T=`mktemp -d`; clang -fobjc-arc -O2 -framework Cocoa -o "$T/iconrender" ../src/launcher/iconrender.m; "$T/iconrender" app/BehistunClassic.icon "$T/BehistunClassic.iconset"; iconutil -c icns -o "$R/BehistunClassic.icns" "$T/BehistunClassic.iconset"; rm -rf "$T"; fi
sed "s,@VERSION@,$V,g" app/Info.plist > "$P/Contents/Info.plist"; printf 'APPLClsc' > "$P/Contents/PkgInfo"
xattr -cr "$P" 2>/dev/null || true; codesign -s - -f "$R/ClassicDockProxy" "$R/gzfeed" "$R/tbepatch" 2>/dev/null; codesign -s - -f "$P" 2>/dev/null
echo "built $P"
