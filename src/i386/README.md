# 32-bit Intel programs

Scion runs 64-bit programs. If a program has only 32-bit Intel code (Mac OS X 10.4 to 10.14), Scion starts `lib/oldmac` in
its place. You give Scion the original app or screen saver; nothing in it changes:

    bin/scion MacSwear.app
    bin/scion LotsaSnow.saver

`oldmac` is a 64-bit macOS program. It loads the old program, runs its i386 code, registers its classes with the 64-bit
Objective-C runtime and converts the messages and function calls between the two.

- `oldmac.m`: the loader, the objects, the messages and the functions.
- `x86i.c`: the interpreter. `x86j.inc`: translates hot code to arm64. On Intel all code is interpreted.
- `screensaver.m`: `ScreenSaverView`, `ScreenSaverDefaults` and a window with an Options sheet.

The loader (`src/dyld.cpp`, `map_main`) selects `oldmac` only if there is no 64-bit code in the file.

## On macOS itself

Current macOS cannot run 32-bit programs either. `native.sh OLD.app NEW.app` makes a copy of an app with `oldmac`, built with
Xcode's tools (`-DOLDMAC_NATIVE`), as its program; it needs nothing else of Scion. MacSwear 1.0 works so on macOS 27 (arm64).

## Limits

Two programs are known to work: MacSwear 1.0 and LotsaSnow 1.2. The C functions and the instructions are those that they use.
Not supported: PowerPC code, threads, exceptions, categories and static constructors in the 32-bit code, and programs
without a symbol table. In LotsaSnow the clock stays invisible, and "Snow falling on desktop" shows a gray background.

## Switches

- `OLDMAC_CHECK=1` lists the functions and methods that the program names and nothing provides.
- `OLDMAC_TRACE=1` prints every converted message.
- `OLDMAC_NOJIT=1` turns the translation off. `OLDMAC_TRACEJIT=1` lists what it translates.

`tests/i386/mkold.py` makes the small app of the regression tests. `experiments/i386` has the speed and accuracy test.
