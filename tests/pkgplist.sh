#!/bin/bash
# installer-shim, a package's Info.plist and "._" files of folders: one with <integer>1.1</integer> (Office 2008) installs at its own
# location, an unreadable one fails and installs nothing. Usage: tests/pkgplist.sh [ROOT] (no password, writes to /tmp only)
ROOT="${1:-/Library/Behistun}"; SHIM="$(cd "$(dirname "$0")/.." && pwd)/scripts/installer-shim"
W=$(mktemp -d /tmp/pkgplist.XXXXXX); trap 'rm -rf "$W"' EXIT
mkdir -p "$W/in/Folder"; echo x > "$W/in/Folder/file"; mkdir "$W/in/Folder/A.app"
# A.app's Finder flags with an empty resource fork at an odd place, as Office 2008's packages have it
echo 00051607000200000000000000000000000000000000000000020000000900000032000000200000000200000052acb000000000000000000000200000000000000000000000000000000000000000000000 | xxd -r -p > "$W/in/Folder/._A.app"
pkg() {   # pkg <name> <plist line>
    mkdir -p "$W/$1.pkg/Contents/Resources" "$W/$1"
    ( cd "$W/in" && find . | sort | /usr/bin/cpio -o --quiet ) | gzip > "$W/$1.pkg/Contents/Archive.pax.gz"
    printf '<?xml version="1.0" encoding="UTF-8"?>\n<plist version="1.0"><dict>\n%s\n<key>IFPkgFlagDefaultLocation</key><string>/Applications</string>\n</dict></plist>\n' \
        "$2" > "$W/$1.pkg/Contents/Info.plist"
    OAH_PKG_EMULATE=1 OAH_BEHISTUN_ROOT="$ROOT" "$SHIM" -pkg "$W/$1.pkg" -target "$W/$1" > "$W/$1.log" 2>&1
}
bad=0
check() { if eval "$2"; then echo "ok $1"; else echo "FAILED $1"; bad=1; fi; }
pkg good '<key>IFMajorVersion</key><integer>1</integer>'; check "normal package" "[ $? = 0 ] && [ -f '$W/good/Applications/Folder/file' ]"
pkg office '<key>IFMajorVersion</key><integer>071201.1</integer>'; check "integer with a point" "[ $? = 0 ] && [ -f '$W/office/Applications/Folder/file' ]"
check "a folder's Finder flags" "xattr '$W/office/Applications/Folder/A.app' | grep -q FinderInfo && [ ! -e '$W/office/Applications/Folder/._A.app' ]"
pkg broken '<key>IFMajorVersion</key><nonsense>'; check "unreadable plist" "[ $? != 0 ] && [ -z \"\$(ls '$W/broken')\" ]"
# a script that takes a file of the metapackage around its package
M="$W/meta.mpkg/Contents"; mkdir -p "$M/Packages" "$M/Plugins"; echo found > "$M/Plugins/info"
pkg in '<key>IFMajorVersion</key><integer>1</integer>'; mv "$W/in.pkg" "$M/Packages/in.pkg"
printf '#!/bin/sh\ncp "$1/../../Plugins/info" "$3/info"\n' > "$M/Packages/in.pkg/Contents/Resources/postflight"; chmod 755 "$M/Packages/in.pkg/Contents/Resources/postflight"
OAH_PKG_EMULATE=1 OAH_BEHISTUN_ROOT="$ROOT" "$SHIM" -pkg "$M/Packages/in.pkg" -target "$W/in" > "$W/in.log" 2>&1
check "a file of the metapackage" "[ -f '$W/in/info' ] && [ -d '$M/Plugins' ]"
exit $bad
