#!/bin/bash
# Build Behistun's PowerPC media browser plug-ins (iPhoto, iTunes, Movies, GarageBand, Photo Booth) - on a Snow
# Leopard Mac with Xcode 3 (gcc -arch ppc). usage: build.sh OUTDIR   (then copy OUTDIR/*.ilmbplugin to the repo's
# bin/ilmbplugins; install.sh puts them in ROOT/Library/Application Support/iLifeMediaBrowser/Plug-Ins)
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
OUT="${1:-$HERE/build}"
mkdir -p "$OUT"
CF="-arch ppc -mmacosx-version-min=10.5 -Os -Wall -Wno-unused-function -bundle -undefined dynamic_lookup -framework Foundation -framework AppKit"
mk() {   # mk NAME CLASS SOURCE_ID SOURCES... [-D...]
  local name="$1" cls="$2" src="$3"; shift 3
  local b="$OUT/Behistun $name.ilmbplugin"
  rm -rf "$b"; mkdir -p "$b/Contents/MacOS" "$b/Contents/Resources"
  gcc $CF -DBHLoader=BHLoader_$(echo "$name" | tr -d " ") -o "$b/Contents/MacOS/Behistun $name" "$HERE/ilmb_common.m" "$@"
  cat > "$b/Contents/Info.plist" <<EOF
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
	<key>CFBundleDevelopmentRegion</key><string>English</string>
	<key>CFBundleExecutable</key><string>Behistun $name</string>
	<key>CFBundleIdentifier</key><string>com.behistun.ilmb.$(echo "$name" | tr -d ' ')</string>
	<key>CFBundleInfoDictionaryVersion</key><string>6.0</string>
	<key>CFBundleName</key><string>Behistun $name</string>
	<key>CFBundlePackageType</key><string>BNDL</string>
	<key>CFBundleShortVersionString</key><string>1.0</string>
	<key>CFBundleVersion</key><string>1</string>
	<key>ILPluginAPIVersionKey</key><string>1</string>
	<key>ILPluginSourceIdentifierKey</key><string>$src</string>
	<key>ILPluginVersionKey</key><string>2.0</string>
	<key>NSPrincipalClass</key><string>$cls</string>
</dict>
</plist>
EOF
  echo "built $b ($(lipo -info "$b/Contents/MacOS/Behistun $name" | sed 's/.*: //'))"
}
mk iPhoto BHiPhotoPlugin com.apple.iPhoto "$HERE/BHiPhotoPlugin.m"
mk iTunes BHiTunesPlugin com.apple.iTunes "$HERE/BHiTunesPlugin.m"
mk Movies BHMoviesFolderPlugin com.apple.iLifeMediaBrowser.MoviesFolder "$HERE/BHFolderPlugins.m" -DBH_PLUGIN=1
mk GarageBand BHGarageBandPlugin com.apple.GarageBand "$HERE/BHFolderPlugins.m" -DBH_PLUGIN=2
mk "Photo Booth" BHPhotoBoothPlugin com.apple.PhotoBooth "$HERE/BHFolderPlugins.m" -DBH_PLUGIN=3
