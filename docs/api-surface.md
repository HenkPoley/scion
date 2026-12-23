# API surface

What Scion's libraries implement, counted from the sources by [`scripts/api-surface.py`](../scripts/api-surface.py)
(`python3 scripts/api-surface.py` rewrites this page; CI can run it with `--check`). Counts show how big each part
is and how it grows. They are **not a percentage of Apple's API**: Apple publishes no complete list to measure
against, and Scion does not copy one. For what a given app lacks, see [compatibility.md](compatibility.md#when-an-app-does-not-start).

## Objective-C and C libraries

| Library (source folder) | Classes | Categories | Methods | Files |
|---|---:|---:|---:|---:|
| Foundation (`src/foundation`) | 162 | 51 | 2437 | 18 |
| AppKit, CoreGraphics, CoreText, CoreLocation, IOKit (`src/appkit`) | 194 | 59 | 2410 | 21 |
| Metal, Metal 4, MetalFX (`src/metal`) | 74 | 7 | 621 | 3 |
| GameController (`src/gamecontroller`) | 23 | 0 | 131 | 1 |
| Objective-C runtime (`src/objc`) | 8 | 0 | 88 | 1 |

## Swift libraries

| Library (source folder) | Public types | Public members | Files |
|---|---:|---:|---:|
| Charts (`src/swift/Charts`) | 28 | 105 | 1 |
| Combine (`src/swift/Combine`) | 44 | 222 | 1 |
| CryptoKit (`src/swift/CryptoKit`) | 4 | 9 | 1 |
| SwiftUI (`src/swift/SwiftUI`) | 326 | 1579 | 23 |
| Symbols (`src/swift/Symbols`) | 7 | 14 | 1 |
| UniformTypeIdentifiers (`src/swift/UniformTypeIdentifiers`) | 1 | 54 | 1 |
| WidgetKit (`src/swift/WidgetKit`) | 7 | 14 | 1 |
| **All Swift sources** | 458 | 2269 | 36 |

Methods are counted by declaration (`- (` and `+ (` at the start of a line). A category adds methods to a class
defined elsewhere. A Swift "member" is a public `func`, `var`, `let`, `init` or `subscript`; "All Swift sources"
also counts the loose files in `src/swift` that belong to no folder above.
