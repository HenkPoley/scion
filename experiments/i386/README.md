# Speed and accuracy test of `src/i386`


`src/i386/x86i.c` interprets the i386 instructions that GCC 4.0 emits. `run10.c` loads the i386 slice of the original
MacSwear 1.0 and runs its game code with stubs for OpenGL. `ref.cpp` does the same run over the public 1.0 source,
compiled natively; both print a hash of everything they draw.

    llvm-lipo -thin i386 MacSwear -output ms.i386
    F="-O2 -ffp-contract=off -fno-strict-aliasing -w"
    clang $F -I../../src/i386 run10.c ../../src/i386/x86i.c -lm -o run10
    MS10=ms.i386 ./run10 LEVEL(0-19) DETAIL(0-4) LOOK(0-1) STARS(0-4) FRAMES SNAKE_LENGTH(0: normal) HASH(0-1)

For `ref`, copy the 1.0 source (`*.cpp`, `*.h`) to `nat/`, remove the `game::`, `skittler::` and `apple::` prefixes inside
the class bodies, and make `rand_box` in `vector_template.h` draw z, y, x in that order (GCC evaluated the arguments from the right):

    clang++ $F -std=gnu++98 -Igl ref.cpp nat/*.cpp -lm -o ref

`check.c` (build `x86i.c` with `-DX86_CHECK`) compares the length of every decoded instruction with a list of addresses.
