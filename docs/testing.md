# Testing

Scion's regression suite is a set of small macOS programs, each checking one area and printing a known line when
everything passed (`CXX OK`, `METAL CUBE OK`, `APPKIT OK`...). They are compiled on Linux, without Apple's tools, and run
through Scion: natively on Linux (`bin/scion`), on Windows, or through `scion.exe` under Wine on Linux (how CI
checks the Windows build without a Windows machine).

```sh
tests/build.sh        # build the test programs -> out/tests
tests/run.sh          # run them under Wine          (Linux)
tests/run.ps1         # run them natively            (Windows: powershell -ExecutionPolicy Bypass -File tests\run.ps1)
tests/run.sh Metal    # only the tests whose name contains "Metal"
SCION=$PWD/bin/scion tests/run.sh   # the native Linux host, no Wine (see the skip list in .github/workflows/ci.yml)
tests/fuzz/run.sh 60  # fuzz the readers of files that come with an app, 60 s each (see below)
```

On an ARM (aarch64) Linux machine, `SCION=$PWD/bin/scion tests/run.sh` runs the arm64 cases with the host built
there (see [building.md](building.md)); CI's `linux-arm64` job does that on GitHub's ARM runners, skipping only x86_64,
with Metal built there too (49 cases pass). The `android-test` job runs the command-line arm64 cases the
same way with `bin/scion-android`, the Android build of the host (`SCION=$PWD/bin/scion-android tests/run.sh`).

`tests/build.sh` and `tests/run.sh` work in parallel, `JOBS` at a time (the number of CPUs by default); `run.sh` reports
in the order of the list, and runs `scion install` / `scion uninstall` last, one after the other.

Both runners read the same list, [`tests/cases.txt`](../tests/cases.txt): one test per line with its name, the output it
must contain, the exit code it must end with, optional environment variables, and the program with its arguments.
`{arch}` runs a line for x86_64 and for arm64. A test whose program is missing is reported as skipped, so the optional
parts below never fail the run. A test that cannot run on this host prints the reason and exits with 77: the runners
report it as skipped, with its name and the reason. A test that runs longer than `SCION_TEST_TIMEOUT` seconds (180 by default) fails, and
the full output of every failed test is kept in `out/tests/failed-logs`.

## What the suite covers

| Area | Tests (in `tests/`) |
|---|---|
| Loader and libSystem | `c/hello.c` (classic binds and chained fixups), `c/dylib` (`@rpath`, a TLV), `c/mach_signals.c`, `c/gcd.c`, `gcd/sources.c`, `c/jit.c` (generated code), `c/remap.c` (`mach_vm_remap`), `go/signals` (Go's signals and asynchronous preemption) |
| C++ | `cpp/cxx.cpp` (exceptions, STL, iostream, threads, regex, filesystem), `cpp/threads.cpp` |
| Objective-C and Foundation | `objc/runtime.m` (no Foundation), `objc/exceptions.m`, `objc/foundation.m`, `objc/foundation2.m`, `objc/regex.m` (cases checked against Python's `re`), `objc/invocations.m` |
| Metal | `metal/compute.m`, `triangle.m`, `cube.m`, `texture.m` (Apple-compiled sample shaders from Indium's test folder), `ng.m` (modern AIR made by `metal/air/mkmetallib.py`), `msl.m` (MSL compiled at run time), `window.m` (`CAMetalLayer`), `metalfx.m` |
| AppKit and input | `appkit/appkit.m`, `dialogs.m`, `drawing.m`, `autolayout.m`, `objc/autolayout.m`, `objc/table_views.m`, `objc/status_item.m`, `gamepad/gamepad.m`, `gamepad/keyboard.m`, `audio/audio.c`, `audio/sound.m` |
| Swift | `swift/*.swift`: the language, Concurrency, Combine, SwiftUI (`swiftui.swift`; `navigation.swift`: navigation, grids; `animation.swift`: animations and transitions on a stopped clock; `layout.swift`: an app's own layouts; `toolbar.swift`: toolbars; `keyframes.swift`: phase and keyframe animators; `transitions.swift`: the Transition protocol, CustomAnimation; `shapes.swift`: animatable shapes, views and modifiers; `forms.swift`: group boxes, sections, text fields, onSubmit, onChange and other APIs real apps use; `tables.swift`: tables, format styles and the Foundation, os, UniformTypeIdentifiers and Symbols APIs of macOS 12-14; `charts.swift`: Swift Charts; `desktop.swift`: split views, disclosure groups, steppers, file documents and other desktop-app APIs), the Darwin/Dispatch/Foundation overlays, property lists and bundles (`Sample.app`). `swift/abi.sh` checks that SwiftUI exports Apple's mangled names for the APIs listed in `swift/swiftui-abi.txt`, Charts those in `swift/charts-abi.txt`, and CryptoKit, the Foundation overlay and UniformTypeIdentifiers those in `swift/cryptokit-abi.txt`, `swift/foundation-abi.txt` and `swift/uti-abi.txt`. |
| Desktop integration | `scion install` / `scion uninstall` of a small app bundle (Start menu on Windows, freedesktop.org on Linux) |
| Real programs | class-dump (built from source), and the third-party apps below |

Windows have no user to click them: tests inject input through host hooks (`UI_INJECT`, `UI_PAD_INJECT`,
`UI_RAW_INJECT`), and `SCION_TEST_GUI` / `SCION_TEST_CLICK` make any GUI app report its windows, documents and status
icons after a few seconds and quit. That is how the third-party apps are checked.

## Optional parts

| Part | Needs | Notes |
|---|---|---|
| Go test | `go` | cross-compiled for `GOOS=darwin` |
| Swift tests | `SWIFT_TC` and Scion's Swift build (`out/swift`) | see [building.md](building.md). On GitHub, `.github/workflows/swift.yml` builds Combine and SwiftUI and runs these tests (native host and Wine) whenever Swift code changes, with the Swift runtime and overlays cached between runs. |
| class-dump | `git` and network | GPLv2, cloned and built in a temporary folder by `tests/apps/class-dump.sh`; not part of Scion |
| Metal sample shaders | `deps/indium` (`scripts/fetch-deps.sh`) | Apple's sample `.metallib` files from Indium's tests, copied at build time |
| Third-party apps | `tests/apps/fetch.sh` (curl, tar, unzip; 7z for Hex Fiend's `.dmg`) | esbuild 0.28.2, Biome 2.6.2, SwiftFormat 0.64.5, Itsycal 0.15.15, Reminders MenuBar 2.2.0, Hex Fiend 2.18.1, Whisky 2.3.5, PureMac 3.4.0, eul 1.6.2, downloaded from their official releases into `out/tests/apps`. None of them is redistributed by Scion. The Swift workflow fetches Whisky, PureMac and eul: it runs their cases, and reports what PureMac and eul print and the imports Scion still lacks for them. |

## Running under Wine

`tests/run.sh` needs Wine (64-bit), a display and Vulkan:

- With no `DISPLAY`, it starts `Xvfb :88`. Wine's null display driver gives windows no size, so the window tests need a
  real (or virtual) X server. Tests that move the pointer with XTest and grab it (the menu bar's) get one each, from
  `DISPLAY=:N` in their line of `cases.txt`.
- With no session bus, it starts one (`dbus-daemon`), for the tray tests on the native Linux host (the icon, and its
  menu as the tray reads it).
- Mesa's **lavapipe** (`mesa-vulkan-drivers`) provides Vulkan on the CPU, so the Metal tests run without a GPU, slowly.
- The runner restarts `wineserver` first: one started without a display hides the GPU from Vulkan.
- If Wine aborts with `free(): invalid pointer` in a container, create its runtime directory (`mkdir -p /run/user/$(id -u)`).

## Fuzzing

`tests/fuzz/run.sh [SECONDS]` builds libFuzzer targets (clang 18 with `libclang-rt-18-dev`; ASan and UBSan) for the code
that reads files an app brings with it, and runs each for the given time (60 s by default), seeded from `out/tests`:

| Target | Reads |
|---|---|
| `fuzz_macho.cpp` | the Mach-O loader (`src/dyld.cpp` and `src/readers`, in Rust, built with libFuzzer's coverage): universal files, load commands, segments and sections, the export trie, rebase and bind opcodes, chained fixups |
| `fuzz_bundle.cpp` | `Info.plist` (XML and binary) and `.icns`, read by `scion install` (`src/bundle.h` on top of `src/readers`, in Rust) |
| `fuzz_lzfse.cpp` | the LZFSE decoder of compiled asset catalogs (`src/appkit/lzfse.m`) |
| `fuzz_metallib.cpp` | the `.metallib` container reader air2spv takes its functions from (`src/readers`, in Rust) |

Findings stay in `out/fuzz/<target>/` (`crash-*`, `timeout-*`, `oom-*`); `out/fuzz/<target>/fuzz FILE` replays one. CI
fuzzes for 1 minute per target. The Foundation readers (property lists, JSON, keyed archives) run inside the guest and
are not fuzzed this way.

## The shader cache format

`tests/host/a2s_cache.cpp` checks that a translation survives the trip to disk and that a damaged, cut or foreign file
is a miss, not a result. It runs on the build machine, not through Scion; the command is in the file (it needs Indium
fetched and patched, `scripts/fetch-deps.sh`).

## The AIR corpus

`scripts/air-corpus.sh` measures the AIR → SPIR-V translator (`src/metal/air2spv`) on a corpus of real shaders:
[metal2vulkan](https://github.com/steelbrain/metal2vulkan)'s public fixtures, about 3,800 entry points written for
its own tests and compiled by Apple's Metal compiler, fetched at a pinned commit (never committed or shipped here).
Each entry is translated on its own and its SPIR-V checked with `spirv-val` for Vulkan 1.3; `out/air-corpus.tsv` lists
the result of each beside metal2vulkan's own on lavapipe, with the reason for every refusal. It needs `llvm-20-dev`,
`spirv-tools` and Indium's headers (`scripts/fetch-deps.sh`).

`tests/metal/air/corpus-baseline.txt` holds the entries that translate today; the script fails when one stops, and CI
runs it on every pull request (the `air-corpus` job, whose summary gives the counts). A change that makes more entries
translate adds them with `scripts/air-corpus.sh --update`. The corpus checks that SPIR-V is valid, not that it
computes what Metal does: the Metal tests run shaders and check their results.

## Check OpenGL presentation

Run the OpenGL window test for each guest architecture. It checks the color of the
drawable and the bottom view before each swap. It also checks that a change to the
bottom view updates its texture. On Linux it needs an X server and a desktop OpenGL driver
(Mesa's software renderer will do, for example under Xvfb).

Set `SCION_TRACE_GL=1` to log the viewport, time between swaps and number of texture
uploads. Set `SCION_PROFILE_FRAMES=1` for ARM64 guests to record host calls, event
waits and instruction reads when a frame takes more than 25 ms. The times overlap.
The swap trace ends when the driver returns. The host call also includes the time
to queue diagnostics. A worker writes these messages in order. If 128 messages
are pending, Scion discards new messages and reports the count.

Use `SCION_GL_BITMAP=1` to compare bitmap composition with direct presentation.
Use `SCION_GL_VERIFY=1` to sample the back buffer. Disable this option before you
measure frame times because a pixel read can stall the renderer.

## Writing a test

1. Add a small program under `tests/<area>/` that checks what you implemented and prints `<NAME> OK` when every check
   passes (and the failing checks otherwise). Look at an existing test of the same area for the `CHECK` macro.
2. Build it in `tests/build.sh` (usually one `prog` line) and add a line to `tests/cases.txt`.
3. Run it for both architectures before sending the change.

Tests should not depend on timing more than necessary, on the network, or on files outside `out/tests`.
