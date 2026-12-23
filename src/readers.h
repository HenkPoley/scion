/* readers.h — the C interface of scion-readers (src/readers, Rust): the readers of the files that come with an app.
 * Built as a static library by src/build.sh (cargo). */

#pragma once
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* ======================================================================= Mach-O (src/dyld.cpp) */

/* the slice to load: want = the CPU type to require, or 0 to prefer x86_64 (else arm64) */
bool scion_macho_slice(const uint8_t *file, size_t n, uint32_t want, size_t *off, size_t *len);
/* no 64-bit slice, but one of 32-bit Intel code */
bool scion_macho_only_i386(const uint8_t *file, size_t n);

/* load commands, reported to cmd(ctx, kind, value); value is an offset from the slice unless noted */
enum { SCION_LC_SEGMENT = 1, SCION_LC_DYLD_INFO, SCION_LC_CHAINED_FIXUPS, SCION_LC_EXPORTS_TRIE,
       SCION_LC_MAIN /* entry offset from __TEXT */, SCION_LC_UNIXTHREAD /* pc */,
       SCION_LC_DYLIB /* name */, SCION_LC_WEAK_DYLIB, SCION_LC_REEXPORT_DYLIB, SCION_LC_ID_DYLIB, SCION_LC_RPATH };
struct ScionMachoLayout { uint64_t lo, hi; bool arm; };   /* mapped address range */
/* an error, or NULL with *out filled in */
const char *scion_macho_commands(const uint8_t *slice, size_t n, void *ctx, void (*cmd)(void *ctx, uint32_t kind, uint64_t value),
                                 struct ScionMachoLayout *out);

/* the export trie; false when malformed (the entries reported so far stand) */
bool scion_macho_exports(const uint8_t *trie, size_t n, void *ctx,
                         void (*sym)(void *ctx, const uint8_t *name, size_t len, uint64_t value, bool absolute),
                         void (*reexport)(void *ctx, const uint8_t *name, size_t len, int32_t ordinal, const uint8_t *import, size_t import_len));

/* rebase and bind a mapped image: chained fixups when `chained` is set, else LC_DYLD_INFO's streams */
struct ScionMachoLink {
    uint8_t *mem; size_t size; int64_t slide; uint64_t mh_rt;
    const uint64_t *segs; size_t nsegs;            /* every LC_SEGMENT_64's vmaddr, in order */
    const uint8_t *chained; size_t chained_n;
    bool dyld_info;
    const uint8_t *rebase; size_t rebase_n;
    const uint8_t *bind; size_t bind_n;
    const uint8_t *lazy; size_t lazy_n;
    void *ctx;
    uint64_t (*resolve)(void *ctx, int32_t ordinal, const char *name, bool weak);
};
const char *scion_macho_link(const struct ScionMachoLink *l);   /* an error, or NULL */

/* ======================================================================= Info.plist and .icns (src/bundle.h) */
/* a property list, reported once read whole: ev(ctx, kind, bytes, len); false (nothing reported) if it is not one */
enum { SCION_PLIST_STR = 1, SCION_PLIST_ARRAY, SCION_PLIST_DICT, SCION_PLIST_END, SCION_PLIST_KEY };
bool scion_plist_parse(const uint8_t *f, size_t n, void *ctx, void (*ev)(void *ctx, uint32_t kind, const uint8_t *s, size_t len));
/* the PNG images of an .icns, the first of each width */
void scion_icns_pngs(const uint8_t *f, size_t n, void *ctx, void (*png)(void *ctx, uint32_t width, size_t off, size_t len));

/* ======================================================================= .metallib (src/metal/air2spv) */
/* each function's name and the offset and length of its bitcode in the file; an error, or NULL */
const char *scion_metallib_functions(const uint8_t *d, size_t n, void *ctx,
                                     void (*func)(void *ctx, const uint8_t *name, size_t len, size_t off, size_t size));

#ifdef __cplusplus
}
#endif
