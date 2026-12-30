#!/bin/bash
# install_java.sh [--leopard] ARCHIVE - add PowerPC Java runtimes to Behistun.
#
# ARCHIVE is made from Apple's installers by import/java/import_java_from_media.sh (Tiger DVD and Apple's
# Java updates), or on a PowerPC Mac by import/tiger/export_java_from_tiger.sh. The Java versions in
# it (1.3.1, 1.4.2, 5.0) go into the PowerPC system tree of this Behistun install, next to the Snow
# Leopard files; this Mac's own /System and /Library/Java are not touched. Afterwards:
#     /Library/Behistun/rjava -version            Java 5 (the default), or -j 1.4 / -j 1.3 for the others
#     /Library/Behistun/rjava javac Hello.java    the other Java tools work the same way
# Running it again with a newer archive replaces the versions it contains.
# --leopard: into the subsystem for 64-bit Mac OS X PowerPC (its folder Leopard) instead, next to the Java 5 that
# Leopard's updates bring, which stays: rjava --leopard -j 1.4 -version
set -e
LEO=; [ "$1" = --leopard ] && { LEO=--leopard; shift; }
ARCH="$1"
ROOT="$(cd "$(dirname "$0")/.." && pwd -P)"
TREE="$ROOT${LEO:+/Leopard}"
JV="$TREE/System/Library/Frameworks/JavaVM.framework/Versions"
if [ -z "$ARCH" ] || [ ! -f "$ARCH" ]; then
  echo "usage: $0 [--leopard] Behistun-Java-PPC.tar.gz   (made by import/java/import_java_from_media.sh, or by"
  echo "       import/tiger/export_java_from_tiger.sh on a PowerPC Mac)"; exit 1
fi
case "$ARCH" in /*) ;; *) ARCH="$(pwd)/$ARCH";; esac
. "$ROOT/tools/macho.sh"
if [ ! -d "$TREE/System/Library/Frameworks" ] || [ ! -x "$ROOT/behistun" ]; then
  echo "Behistun is not installed in $TREE (install it first)."; exit 1
fi
if [ "$(id -u)" != 0 ] && { [ ! -w "$TREE/System/Library/Frameworks" ] || [ "$(stat -f %u "$ROOT")" = 0 ]; }; then
  echo "$ROOT belongs to the system: asking for administrator rights."
  exec sudo "$0" $LEO "$ARCH"
fi
if ! tar -tzf "$ARCH" ./.manifest.txt >/dev/null 2>&1 && ! tar -tzf "$ARCH" .manifest.txt >/dev/null 2>&1; then
  echo "$ARCH is not a Behistun Java export (no .manifest.txt in it)."; exit 1
fi
T="${TMPDIR:-/tmp}/behistun-java-install.$$"
mkdir -p "$T"; trap 'rm -rf "$T"' EXIT
echo "Unpacking $(basename "$ARCH") ..."
tar -xzpf "$ARCH" -C "$T"
sed 's/^/  /' "$T/.manifest.txt"
SV="$T/System/Library/Frameworks/JavaVM.framework/Versions"
[ -d "$SV" ] || { echo "No Java versions in the archive."; exit 1; }
mkdir -p "$JV"

# the Java versions (folders and their 1.x links); "A" stays Snow Leopard's (it starts all of them)
n=0
for d in "$SV"/*; do
  v=$(basename "$d")
  case "$v" in A|Current|CurrentJDK) continue;; esac
  if [ -L "$d" ]; then
    case "$(readlink "$d")" in /*) continue;; esac   # e.g. Leopard's 1.6.0 -> an Intel-only JDK
    ln -sfh "$(readlink "$d")" "$JV/$v"; continue
  fi
  # Leopard's own Java 5 (1.5.0_30) is newer than the archive's
  if [ -n "$LEO" ] && [ -x "$JV/$v/Commands/java" ] && [ "$v" = 1.5.0 ]; then echo "kept Java $v (Leopard's own)"; continue; fi
  # a placeholder (Leopard's updates carry an empty 1.3.1 / 1.4.2) never replaces a working version
  if [ ! -x "$d/Commands/java" ] && [ -x "$JV/$v/Commands/java" ]; then echo "kept Java $v (the archive has no runtime for it)"; continue; fi
  rm -rf "$JV/$v.new"; ditto "$d" "$JV/$v.new"
  [ "$(id -u)" = 0 ] && chown -R root:admin "$JV/$v.new"
  rm -rf "$JV/$v"; mv "$JV/$v.new" "$JV/$v"
  echo "installed Java $v"; n=$((n + 1))
done
[ $n -gt 0 ] || [ -n "$LEO" ] || { echo "No Java versions in the archive."; exit 1; }
# JavaVM's own sub-frameworks that Java 5 from the Leopard updates links (A/Frameworks: JavaNativeFoundation,
# JavaRuntimeSupport). Snow Leopard's are Intel-only; one without PowerPC code is replaced.
for f in "$SV"/A/Frameworks/*.framework; do
  [ -d "$f" ] || continue
  b=$(basename "$f" .framework); dst="$JV/A/Frameworks/$b.framework"
  if [ -f "$dst/Versions/A/$b" ] && macho_has "$dst/Versions/A/$b" ppc; then echo "kept A/Frameworks/$b.framework"; continue; fi
  mkdir -p "$JV/A/Frameworks"; rm -rf "$dst.new"; ditto "$f" "$dst.new"
  [ "$(id -u)" = 0 ] && chown -R root:admin "$dst.new"
  rm -rf "$dst"; mv "$dst.new" "$dst"; echo "added A/Frameworks/$b.framework"
done
# default version for programs that ask for "the current JDK": the newest one
# Tiger JDKs (JavaForMacOSX10.4Release9.pkg) have no :JavaVM dict in Resources/Info.plist at all,
# and Leopard JDKs cap JVMMaximumFrameworkVersion (12.*.*) and JVMMaximumSystemVersion (10.5.*);
# either causes Snow Leopard JavaApplicationStub (JavaVM 13.x on 10.6.8) to reject the JVM with
# "No compatible version of Java 1.5+ is available". Populate/update :JavaVM for every installed JDK.
for v in 1.5.0 1.4.2 1.3.1; do
  if [ -d "$JV/$v/Home" ]; then
    [ -e "$JV/$v/Home/bundle" ] || ln -s "../" "$JV/$v/Home/bundle"
    [ -e "$JV/$v/Home/shared_bundle" ] || ln -s "../../../" "$JV/$v/Home/shared_bundle"
  fi
  pl="$JV/$v/Resources/Info.plist"
  [ -f "$pl" ] || continue
  plat="${v%.*}"
  if ! /usr/libexec/PlistBuddy -c "Print :JavaVM" "$pl" >/dev/null 2>&1; then
    /usr/libexec/PlistBuddy       -c "Add :JavaVM dict"       -c "Add :JavaVM:JVMCapabilities array"       -c "Add :JavaVM:JVMCapabilities:0 string JNI"       -c "Add :JavaVM:JVMCapabilities:1 string BundledApp"       -c "Add :JavaVM:JVMCapabilities:2 string WebStart"       -c "Add :JavaVM:JVMCapabilities:3 string Applets"       -c "Add :JavaVM:JVMCapabilities:4 string CommandLine"       -c "Add :JavaVM:JVMPlatformVersion string $plat"       -c "Add :JavaVM:JVMVendor string Apple Inc."       -c "Add :JavaVM:JVMVersion string $v"       -c "Add :JavaVM:JVMMinimumFrameworkVersion string 12.0.0"       -c "Add :JavaVM:JVMMaximumFrameworkVersion string 13.*.*"       -c "Add :JavaVM:JVMMinimumSystemVersion string 10.4.0"       -c "Add :JavaVM:JVMMaximumSystemVersion string 10.6.*"       "$pl" 2>/dev/null || true
  else
    /usr/libexec/PlistBuddy -c "Set :JavaVM:JVMMaximumFrameworkVersion 13.*.*" "$pl" 2>/dev/null || true
    /usr/libexec/PlistBuddy -c "Set :JavaVM:JVMMaximumSystemVersion 10.6.*" "$pl" 2>/dev/null || true
  fi
done
for v in 1.5.0 1.4.2 1.3.1; do [ -d "$JV/$v" ] && { ln -sfh "$v" "$JV/CurrentJDK"; echo "default: $v"; break; }; done

# support files Snow Leopard does not have: the Cocoa-Java bridge and system extensions, launcher
# frameworks, the Java utilities. Files the Snow Leopard tree already has are kept.
copy_missing() {   # copy_missing relative/path
  [ -e "$T/$1" ] || return 0
  if [ -e "$TREE/$1" ]; then echo "kept $1 (already there)"; return 0; fi
  mkdir -p "$(dirname "$TREE/$1")"; ditto "$T/$1" "$TREE/$1"; echo "added $1"
  [ "$(id -u)" = 0 ] && chown -R root:admin "$TREE/$1"
  return 0
}
[ -n "$LEO" ] || copy_missing System/Library/Java   # (Leopard has its own)
for f in "$T"/System/Library/PrivateFrameworks/Java*.framework "$T"/System/Library/Frameworks/JavaEmbedding.framework; do
  [ -e "$f" ] && copy_missing "${f#$T/}"
done
copy_missing Applications/Utilities/Java
if [ -d "$T/Library/Java/Extensions" ]; then
  echo "Note: the PowerPC Mac's /Library/Java/Extensions are not installed (PowerPC programs see this Mac's"
  echo "      /Library/Java/Extensions); copy jars from them by hand if a program needs them."
fi
# functions Snow Leopard renamed (Java 5's AWT): Behistun's libjavashim provides them, and the Java
# libraries that need them are pointed at it (tools/javafix.py)
SHIM=/System/Library/Frameworks/JavaVM.framework/Versions/A/Libraries/libjavashim.dylib
if [ -f "$ROOT/native/libjavashim.dylib" ] && [ -f "$ROOT/tools/javafix.py" ]; then
  mkdir -p "$JV/A/Libraries"
  install -m 755 "$ROOT/native/libjavashim.dylib" "$TREE$SHIM"
  if [ -n "$LEO" ]; then   # Leopard's own Java 5 calls these functions as Leopard has them: only the older ones
    # (with Leopard's own Python: rpython's is the other subsystem's)
    PY="$TREE/System/Library/Frameworks/Python.framework/Versions/2.5"
    for v in 1.3.1 1.4.2; do
      [ ! -d "$JV/$v" ] || OAH_GTB=1 PYTHONHOME="$PY" "$ROOT/ppcx" --root "$TREE" "$PY/bin/python2.5" "$ROOT/tools/javafix.py" "$JV/$v" "$SHIM"
    done
  else "$ROOT/rpython" "$ROOT/tools/javafix.py" "$JV" "$SHIM"; fi
fi
chmod -R go-w "$JV" 2>/dev/null || true
cp "$T/.manifest.txt" "$TREE/java-manifest.txt"
echo "Done. Try:  $ROOT/rjava ${LEO:+$LEO -j 1.4 }-version"
