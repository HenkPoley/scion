/* Runs the game code of the original MacSwear 1.0 i386 binary (path in MS10, a thin i386 file) through x86i.c */
#include "x86i.h"
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/time.h>
#include <unistd.h>
static uint64_t hash; static int hashing; static long glcalls, verts; static void h(const void *p, size_t n);
static x86 cpu; static uint8_t *file; static uint32_t brk_ = 0x100000, symoff, nsyms, stroff, indoff;
#define MEMSZ 0x18000000u
#define U(p) (*(uint32_t *)(p))
static uint32_t sym(const char *name) { for (uint32_t i = 0; i < nsyms; i++) { uint8_t *s = file + symoff + 12 * i; if (s[5] && !(s[4] & 0xe0) && !strcmp((char *)file + stroff + U(s), name)) return U(s + 8); } fprintf(stderr, "no symbol %s\n", name); exit(2); }
static uint32_t alloc(uint32_t n) { uint32_t a = brk_; brk_ = (brk_ + n + 31) & ~15u; if (brk_ > MEMSZ - 0x200000) { fprintf(stderr, "guest heap full\n"); exit(2); } return a; }
#define D(i) (*(double *)&a[i])
#define F(i) (*(float *)&a[i])
#define N(name) static void n_##name(x86 *c, uint32_t *a)
#define M1(f) N(f) { x86_ret_st(c, f(D(0))); }
M1(cos) M1(sin) M1(exp) M1(tan) M1(floor) M1(acos) M1(cbrt)
N(pow) { x86_ret_st(c, pow(D(0), D(2))); } N(cosf) { x86_ret_st(c, cosf(F(0))); } N(sinf) { x86_ret_st(c, sinf(F(0))); }
N(new) { c->r[0] = alloc(a[0]); } N(free) {} N(time) { c->r[0] = 1; }
static uint32_t vp, vs, cp, cs;
N(gl) { glcalls++; } N(glv3) { glcalls++; verts++; h(a, 12); } N(glc3) { glcalls++; h(a, 12); }
N(vptr) { glcalls++; vp = a[3]; vs = a[2]; if (a[0] != 3) exit(5); } N(cptr) { glcalls++; cp = a[3]; cs = a[2]; }
N(arrays) { glcalls++; verts += a[2]; if (hashing) for (uint32_t i = a[1]; i < a[1] + a[2]; i++) { h(mem + vp + i * vs, 12); h(mem + cp + i * cs, 3); } }
N(elems) { glcalls++; h(mem + a[3], a[1] * 4); }

N(missing) { fprintf(stderr, "call from %#x to a function that is not provided\n", U(mem + c->r[4])); exit(4); }
static const struct { const char *n; x86_native f; } NAT[] = { {"_cos",n_cos},{"_sin",n_sin},{"_exp",n_exp},{"_tan",n_tan},{"_floor",n_floor},{"_acos",n_acos},{"_cbrt",n_cbrt},{"_pow",n_pow},{"_cosf",n_cosf},{"_sinf",n_sinf},
    {"__Znwm",n_new},{"__Znam",n_new},{"__ZdlPv",n_free},{"__ZdaPv",n_free},{"_time",n_time},{"_glVertex3f",n_glv3},{"_glColor3f",n_glc3},{"_glVertexPointer",n_vptr},{"_glColorPointer",n_cptr},{"_glDrawArrays",n_arrays},{"_glDrawElements",n_elems} };
static void load(const char *path) {
    int fd = open(path, O_RDONLY); off_t n = lseek(fd, 0, SEEK_END); lseek(fd, 0, SEEK_SET); file = malloc(n); if (fd < 0 || read(fd, file, n) != n) { perror(path); exit(2); }
    mem = mmap(0, MEMSZ, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0); if (mem == MAP_FAILED) { perror("mmap"); exit(2); }
    if (U(file) != 0xfeedface || U(file + 4) != 7) { fprintf(stderr, "not i386\n"); exit(2); }
    x86_init(0x1000, 0x28000);
    uint8_t *p = file + 28;
    for (uint32_t i = 0; i < U(file + 16); i++, p += U(p + 4)) {
        if (U(p) == 1 && U(p + 24) >= 0x1000) memcpy(mem + U(p + 24), file + U(p + 32), U(p + 36));
        else if (U(p) == 2) symoff = U(p + 8), nsyms = U(p + 12), stroff = U(p + 16);
        else if (U(p) == 0xb) indoff = U(p + 56);
    }
    p = file + 28;
    for (uint32_t i = 0; i < U(file + 16); i++, p += U(p + 4)) if (U(p) == 1) for (uint32_t k = 0; k < U(p + 48); k++) {
        uint8_t *s = p + 56 + 68 * k; if ((U(s + 56) & 255) != 8) continue;      /* symbol stubs: bind to our functions */
        for (uint32_t j = 0; j < U(s + 36) / U(s + 64); j++) {
            const char *nm = (char *)file + stroff + U(file + symoff + 12 * U(file + indoff + 4 * (U(s + 60) + j))); x86_native f = n_missing;
            if (!strncmp(nm, "_gl", 3)) f = n_gl;
            for (size_t q = 0; q < sizeof NAT / sizeof *NAT; q++) if (!strcmp(nm, NAT[q].n)) f = NAT[q].f;
            x86_bind(U(s + 32) + j * U(s + 64), f);
        }
    }
    cpu.r[4] = MEMSZ - 0x1000;
}
static uint32_t call(uint32_t fn, int n, const uint32_t *args) { uint32_t sp = cpu.r[4]; cpu.r[4] = (sp - 4 * n) & ~15u; memcpy(mem + cpu.r[4], args, 4 * n); x86_call(&cpu, fn); cpu.r[4] = sp; return cpu.r[0]; }
#define CALL(fn, ...) ({ uint32_t a_[] = { __VA_ARGS__ }; call(fn, sizeof a_ / 4, a_); })
#define VT(o, i) U(mem + U(mem + (o)) + 4 * (i))
static uint32_t g, p, s, keysp, f_sgrand, f_sdraw, f_slive, f_num, f_speed; static int st;
static uint32_t make(const char *cls, uint32_t size) { char b[64]; snprintf(b, sizeof b, "__ZN%zu%sC1Ev", strlen(cls), cls); uint32_t o = alloc(size); CALL(sym(b), o); return o; }
static void e_init(const char *lv) {
    const char *path = getenv("MS10"); load(path ? path : "ms.i386"); CALL(sym("__Z6sgrandm"), 12345);
    g = make("simplegame", 8 << 20); s = make("starfield", 1 << 20); p = make(lv, 4 << 20); keysp = alloc(16);
    f_sdraw = sym("__ZN9starfield4drawE8vector_tIdE"); f_slive = sym("__ZN9starfield4liveEd"); f_num = sym("__ZN9starfield7set_numEii"); f_speed = sym("__ZN9starfield9set_speedEii");
    U(mem + g + 4) = 2;                              /* cameraMode default */
}
static void e_prepare(int d, int l) { CALL(VT(p, 0), p, d, l); }
static void e_stars(int n) { st = n; CALL(f_num, s, n, 4); CALL(f_speed, s, n, 4); }
static void e_setup(void) { CALL(VT(g, 0), g, p); }
static void e_len(double l) { memcpy(mem + g + 436 + 96 + 65536 * 56 + 12, &l, 8); }
static void e_live(double dt, uint8_t *k) { uint32_t d[2]; memcpy(d, &dt, 8); memcpy(mem + keysp, k, 4); CALL(VT(g, 1), g, d[0], d[1], keysp); CALL(f_slive, s, d[0], d[1]); }
static void e_draw(void) { CALL(f_sdraw, s, g + 20 + 96); CALL(VT(g, 2), g); }   /* a vector_t argument is passed by address (it has a copy constructor) */
static int e_over(void) { return CALL(VT(g, 3), g) & 255; }
static int e_score(void) { return U(mem + g + 420); }
static void e_end(int n) {
#ifdef X86_COUNT
    printf(" insns/f(all) %llu", (unsigned long long)cpu.count / n);
#endif
}
#include "drive.h"
