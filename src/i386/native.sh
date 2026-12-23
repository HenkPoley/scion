#!/bin/sh
# native.sh OLD.app NEW.app: a copy of a 32-bit Intel app that runs on current macOS, without Scion. Needs Xcode's tools.
set -e; [ $# = 2 ] && [ ! -e "$2" ] || { echo "usage: native.sh OLD.app NEW.app (NEW.app must not exist)" >&2; exit 2; }
D=$(cd "$(dirname "$0")" && pwd); ditto "$1" "$2"
X="$2/Contents/MacOS/$(plutil -extract CFBundleExecutable raw "$2/Contents/Info.plist")"; mv "$X" "$X.i386"
clang -DOLDMAC_NATIVE -mmacosx-version-min=11.0 -O2 -fblocks -ffp-contract=off -fno-strict-aliasing -w \
  "$D/oldmac.m" "$D/screensaver.m" "$D/x86i.c" -framework AppKit -framework OpenGL -o "$X"
mv "$X.i386" "$2/Contents/Resources/"; ln -s "../Resources/$(basename "$X").i386" "$X.i386"   # code signing wants only signed code in MacOS
codesign -f -s - "$2"
