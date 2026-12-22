# 32-bit Intel programs: MacSwear 1.0 and LotsaSnow 1.2

`oldmac.m` runs the original MacSwear 1.0 (Mac OS X 10.4, PowerPC and 32-bit Intel) on Scion's 64-bit frameworks.
It interprets the i386 code (`x86i.c`), registers the app's classes with the 64-bit Objective-C runtime and converts
the messages between the two.

    sh experiments/i386/wrap.sh MacSwear.app MacSwear10.app
    bin/scion MacSwear10.app

It needs the OpenGL and older-AppKit changes of pull requests #155, #157 and #161. `OLDMAC_CHECK=1` lists the
functions and methods the app names and nothing provides; `OLDMAC_TRACE=1` prints every converted message.
Not supported: threads, exceptions, categories and static constructors in the 32-bit code. The C functions and
instructions are those that the two programs below use.
`check.c` (build `x86i.c` with `-DX86_CHECK`) compares the length of every decoded instruction with a list of addresses.

## Screen savers: LotsaSnow 1.2

`wrap.sh` also takes a screen saver. `screensaver.m` has `ScreenSaverView`, `ScreenSaverDefaults` and a window with an
Options sheet:

    sh experiments/i386/wrap.sh LotsaSnow.saver LotsaSnow.app
    bin/scion LotsaSnow.app

It needs the OpenGL texture calls of this branch. Limits: the clock stays invisible, and "Snow falling on desktop" shows
a gray background (no picture of the desktop).

## Translation

`x86j.inc` translates hot code to arm64; the interpreter runs the rest. `OLDMAC_NOJIT=1` turns it off and
`OLDMAC_TRACEJIT=1` lists what it translates. Both ways must draw the same: see the speed test. On Intel all code is interpreted.

## Speed test

`x86i.c` interprets the i386 instructions that GCC 4.0 emits. `run10.c` loads the i386 slice of the original
MacSwear 1.0 and runs its game code with stubs for OpenGL. `ref.cpp` does the same run over the public 1.0 source,
compiled natively; both print a hash of everything they draw.

    llvm-lipo -thin i386 MacSwear -output ms.i386
    F="-O2 -ffp-contract=off -fno-strict-aliasing -w"
    clang $F run10.c x86i.c -lm -o run10
    MS10=ms.i386 ./run10 LEVEL(0-19) DETAIL(0-4) LOOK(0-1) STARS(0-4) FRAMES SNAKE_LENGTH(0: normal) HASH(0-1)

For `ref`, copy the 1.0 source (`*.cpp`, `*.h`) to `nat/`, remove the `game::`, `skittler::` and `apple::` prefixes inside
the class bodies, and make `rand_box` in `vector_template.h` draw z, y, x in that order (GCC evaluated the arguments from the right):

    clang++ $F -std=gnu++98 -Igl ref.cpp nat/*.cpp -lm -o ref
