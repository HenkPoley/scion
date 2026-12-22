#!/bin/sh
# wrap.sh OLD.app NEW.app: builds oldmac and puts it in a copy of a 32-bit Intel app or screen saver (OLD.saver). ARCH: arm64 (default) or x86_64.
# Run it from the root of Scion, after src/build.sh.
set -e
[ $# = 2 ] && [ -d "$1" ] && [ ! -e "$2" ] || { echo "usage: wrap.sh OLD.app|OLD.saver NEW.app (NEW.app must not exist)"; exit 2; }
a=${ARCH:-arm64} D=$(dirname "$0") L=${LIB:-bin/lib} T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
LD=${LD64:-$(command -v ld64.lld-18 || command -v ld64.lld)}
C="-target $a-apple-macos11 -isysroot sdk/darwin -isystem sdk/include -O2 -fblocks -ffp-contract=off -fno-strict-aliasing -w -fobjc-runtime=macosx-11 -fobjc-exceptions -fconstant-cfstrings"
clang $C -c "$D/oldmac.m" -o "$T/o.o"; clang $C -c "$D/x86i.c" -o "$T/x.o"; clang $C -c "$D/screensaver.m" -o "$T/s.o"
$LD -arch $a -platform_version macos 11.0 11.0 -o "$T/oldmac" "$T/o.o" "$T/x.o" "$T/s.o" $L/AppKit.dylib $L/Foundation.dylib $L/libobjc.A.dylib $L/libSystem.B.dylib
exe=$(sed -n '/<key>CFBundleExecutable</{n;s/.*<string>\(.*\)<\/string>.*/\1/p;}' "$1/Contents/Info.plist")
[ -f "$1/Contents/MacOS/$exe" ] || { echo "no executable in $1"; exit 1; }
cp -R "$1" "$2"; mv "$2/Contents/MacOS/$exe" "$2/Contents/MacOS/$exe.i386"; cp "$T/oldmac" "$2/Contents/MacOS/$exe"; chmod +x "$2/Contents/MacOS/$exe"
echo "$2 is ready"
