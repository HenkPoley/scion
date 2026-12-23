/* Runs a 32-bit Intel Mac OS X app or screen saver (Objective-C 1 metadata, Mac OS X 10.4 era) on the 64-bit frameworks.
 * The app's code is interpreted (x86i.c). Its classes are registered with the 64-bit runtime, so AppKit can create and
 * call them. A message between two of the app's own methods stays in the interpreter; a message to a framework class is
 * converted with the type encoding of the 64-bit method.
 *
 * An object is known to the app by a 32-bit handle: an address in guest memory with the real pointer in the 8 bytes
 * before it. For instances of the app's own classes the instance variables of the app follow at that address.
 * ponytail: one thread; no C++ or Objective-C exceptions through the app's code; no categories, protocols or posing. */
#import <AppKit/AppKit.h>
#include "x86i.h"
#include <fcntl.h>
#include <math.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/time.h>
#include <mach/mach_time.h>
#include <unistd.h>

#ifndef OLDMAC_NATIVE
extern NSString *const NSDragPboard;                /* older name; not in every SDK */
#endif
typedef uint32_t u32; typedef long L;
#define MEMSZ 0x18000000u
#define STACK 0x800000u
#define U(p) (*(u32 *)(p))
#define G(a) U(mem + (u32)(a))
#define F(p) (*(float *)(p))
#define D(p) (*(double *)(p))
static x86 cpu; static uint8_t *file; static int trace;
static u32 text_lo = ~0u, text_hi, heap, cfstr, cfstr_end;
static void fail(const char *fmt, ...) { va_list a; va_start(a, fmt); fprintf(stderr, "oldmac: "); vfprintf(stderr, fmt, a); fprintf(stderr, "\n"); va_end(a); exit(70); }

/* guest heap: blocks of 2^n bytes with their class in the word before them */
static u32 freelist[32];
static u32 galloc(u32 n) {
    int k = 5; while ((1u << k) < n + 16) { if (++k > 28) fail("out of memory: %u bytes", n); }
    u32 a = freelist[k];
    if (a) freelist[k] = G(a); else { a = heap + 16; heap += 1u << k; if (heap > MEMSZ - STACK) fail("the app's memory is full"); G(a - 4) = k; }
    return a;
}
static void gfree(u32 a) { if (a) { u32 k = G(a - 4); G(a) = freelist[k]; freelist[k] = a; } }
static u32 gstr(const char *s) { u32 n = strlen(s) + 1, a = galloc(n); memcpy(mem + a, s, n); return a; }

/* pointer -> guest address */
typedef struct { const void *k; u32 v; } slot;
typedef struct { slot *t; u32 cap, used; } map;
static u32 hashp(const void *k) { uint64_t x = (uintptr_t)k; x ^= x >> 33; x *= 0xff51afd7ed558ccdull; return x >> 32; }
#define DEAD ((void *)1)
static slot *mget(map *m, const void *k) { if (m->cap) for (u32 i = hashp(k) & (m->cap - 1);; i = (i + 1) & (m->cap - 1)) { if (m->t[i].k == k) return &m->t[i]; if (!m->t[i].k) return 0; } return 0; }
static void mput(map *m, const void *k, u32 v) {
    if (m->used * 2 >= m->cap) { map o = *m; u32 live = 0; for (u32 i = 0; i < o.cap; i++) live += o.t[i].k && o.t[i].k != DEAD;
        m->cap = 1024; while (m->cap < live * 4) m->cap *= 2; m->t = calloc(m->cap, sizeof *m->t); m->used = 0;
        for (u32 i = 0; i < o.cap; i++) if (o.t[i].k && o.t[i].k != DEAD) mput(m, o.t[i].k, o.t[i].v); free(o.t); }
    u32 i = hashp(k) & (m->cap - 1); while (m->t[i].k) i = (i + 1) & (m->cap - 1);
    m->t[i].k = k; m->t[i].v = v; m->used++;
}

/* ---- classes, objects and selectors ---- */
typedef struct { Class real; u32 cls, size, ivars; } gclass;
static gclass gc[256]; static int ngc; static map objs, sels;
static gclass *gclass_of(Class c) { for (; c; c = class_getSuperclass(c)) for (int i = 0; i < ngc; i++) if (gc[i].real == c) return &gc[i]; return 0; }
static u32 h_of(id o) {                              /* object -> handle */
    if (!o) return 0;
    slot *s = mget(&objs, o); if (s) return s->v;
    if (object_isClass(o)) class_getInstanceSize((Class)o);   /* prepares the class: before that, Scion does not find class methods of categories */
    gclass *g = object_isClass(o) ? 0 : gclass_of(object_getClass(o)); u32 n = g ? g->size : 8, a = galloc(n + 16) + 16;
    memset(mem + a, 0, n); *(id *)(mem + a - 8) = o; mput(&objs, o, a); return a;
}
static void h_drop(id o) { slot *s = mget(&objs, o); if (s) { gfree(s->v - 16); s->k = DEAD; } }
static id o_of(u32 h) {                              /* handle -> object */
    if (!h) return nil;
    if (h >= cfstr && h < cfstr_end) {               /* a constant string: {isa, flags, bytes, length}; the first use puts its handle in isa */
        if (!G(h)) { u32 fl = G(h + 4); NSString *s = [[NSString alloc] initWithBytes:mem + G(h + 8) length:G(h + 12) * (fl & 0x10 ? 2 : 1) encoding:fl & 0x10 ? NSUTF16LittleEndianStringEncoding : NSMacOSRomanStringEncoding]; G(h) = h_of(s); }
        h = G(h);
    }
    if (h < 0x1000 || h >= MEMSZ) fail("%#x is not an object", h);
    return *(id *)(mem + h - 8);
}
static SEL s_of(u32 p) { return p ? sel_registerName((char *)mem + p) : 0; }
static u32 g_sel(SEL s) { if (!s) return 0; slot *q = mget(&sels, s); if (q) return q->v; u32 a = gstr(sel_getName(s)); mput(&sels, s, a); return a; }

/* ---- type encodings ---- */
typedef struct { char k; int n; } typ;               /* c s S i I q Q f d @ : p v; P: pointer to CGFloat; R: n doubles; N: n integers */
typedef struct { typ ret, a[20]; int n; } sig;
static const char *skip(const char *t) {
    while (strchr("rnNoORVA", *t) && *t) t++;
    if (*t == '^') return skip(t + 1);
    if (*t == '{' || *t == '(' || *t == '[') { int d = 0; do { if (strchr("{([", *t)) d++; else if (strchr("})]", *t)) d--; t++; } while (d); return t; }
    if (*t == '@') { t++; if (*t == '?') t++; else if (*t == '"') t = strchr(t + 1, '"') + 1; return t; }
    return *t ? t + 1 : t;
}
static const char *ptype(const char *t, typ *o) {
    while (*t && strchr("rnNoORVA", *t)) t++;
    const char *e = skip(t); o->n = 1; o->k = *t;
    switch (*t) { case '^': o->k = t[1] == 'd' ? 'P' : 'p'; break; case '*': o->k = 'p'; break; case '#': o->k = '@'; break; case 'l': o->k = 'i'; break; case 'L': o->k = 'I'; break; case 'B': case 'C': o->k = 'c'; break;
    case '{': { int nd = 0, ni = 0; for (const char *p = t; p < e; p++) if (*p == '=') { p++; while (p < e && *p != '{' && *p != '}') { *p == 'd' || *p == 'f' ? nd++ : ni++; p++; } p--; } else if (*p == '}' && p + 1 < e && p[1] != '{' && p[1] != '}') fail("struct type %s", t);
        if (nd && ni) fail("mixed struct %s", t); o->k = nd ? 'R' : 'N'; o->n = nd + ni; } }
    while (*e == '-' || (*e >= '0' && *e <= '9')) e++;
    return e;
}
static sig *psig(const char *t) { sig *s = calloc(1, sizeof *s); t = ptype(t, &s->ret); while (*t) { if (s->n == 20) fail("too many arguments"); t = ptype(t, &s->a[s->n++]); } return s; }
/* `d` in a 64-bit method is CGFloat (float in 32-bit code) or a real double: these arguments are doubles */
static int isdouble(const char *sel, int arg) {
    static const char *const t[] = { "scheduledTimerWithTimeInterval:target:selector:userInfo:repeats:", "2timerWithTimeInterval:target:selector:userInfo:repeats:", "dateWithTimeIntervalSinceNow:", "dateWithTimeIntervalSince1970:", "dateWithTimeIntervalSinceReferenceDate:",
        "initWithTimeIntervalSinceNow:", "addTimeInterval:", "dateByAddingTimeInterval:", "numberWithDouble:", "setDoubleValue:", "setMinValue:", "setMaxValue:", "initWithDouble:", "setAnimationTimeInterval:", 0 };
    static const struct { const char *s; int a; } m[] = { {"performSelector:withObject:afterDelay:", 4}, {"performSelector:withObject:afterDelay:inModes:", 4}, {"keyEventWithType:location:modifierFlags:timestamp:windowNumber:context:characters:charactersIgnoringModifiers:isARepeat:keyCode:", 5} };
    for (int i = 0; t[i]; i++) if (!strcmp(sel, t[i])) return arg == 2;
    for (int i = 0; i < 3; i++) if (!strcmp(sel, m[i].s)) return arg == m[i].a;
    return 0;
}

/* ---- the app calls a framework method ---- */
#ifdef __aarch64__
#define NI 8
#define XS x[0], x[1], x[2], x[3], x[4], x[5], x[6], x[7]
#define XP L x0, L x1, L x2, L x3, L x4, L x5, L x6, L x7
#define XL { x0, x1, x2, x3, x4, x5, x6, x7 }
#define XT L, L, L, L, L, L, L, L
#else
#define NI 6
#define XS x[0], x[1], x[2], x[3], x[4], x[5]
#define XP L x0, L x1, L x2, L x3, L x4, L x5
#define XL { x0, x1, x2, x3, x4, x5 }
#define XT L, L, L, L, L, L
#endif
#define DS d[0], d[1], d[2], d[3], d[4], d[5], d[6], d[7]
#define DT double, double, double, double, double, double, double, double
#define DP double d0, double d1, double d2, double d3, double d4, double d5, double d6, double d7
#define SS s[0], s[1], s[2], s[3], s[4], s[5], s[6], s[7]
#define ST L, L, L, L, L, L, L, L
typedef struct { double v[2]; } R2; typedef struct { double a, b, c, d; } R4; typedef struct { L a, b; } N2;
static u32 narrow(L v) { return v == INT64_MAX ? INT32_MAX : (u32)v; }              /* NSNotFound */
static L widen(u32 v) { return v == INT32_MAX ? INT64_MAX : (int32_t)v; }
static u32 ptr_out(uintptr_t p) { uintptr_t b = (uintptr_t)mem; return p >= b && p < b + MEMSZ ? p - b : 0; }

typedef struct { Class c; u32 gsel, pc; IMP imp; sig *sg; SEL sel; } ent;
static ent cache[4096];
static u32 gmethod(gclass *g, int meta, SEL s, const char **types) {
    u32 cls = meta ? G(g->cls) : g->cls, l = G(cls + 28); if (!l) return 0;
    for (u32 i = 0, n = G(l + 4); i < n; i++) { u32 m = l + 8 + 12 * i; if (s_of(G(m)) == s) { if (types) *types = (char *)mem + G(m + 4); return G(m + 8); } }
    return 0;
}
static ent *find(Class c, u32 gsel) {
    ent *e = &cache[(hashp(c) ^ gsel * 31) & 4095]; if (e->c == c && e->gsel == gsel) return e;
    ent n = { c, gsel }; n.sel = s_of(gsel); int meta = class_isMetaClass(c);
    for (Class k = c; k && !n.pc; k = class_getSuperclass(k)) for (int i = 0; i < ngc; i++) if ((meta ? object_getClass((id)gc[i].real) : gc[i].real) == k) n.pc = gmethod(&gc[i], meta, n.sel, 0);
    if (!n.pc) {
        Method m = class_getInstanceMethod(c, n.sel); if (!m) { fprintf(stderr, "oldmac: %c[%s %s] does not exist\n", meta ? '+' : '-', class_getName(c), sel_getName(n.sel)); return 0; }
        n.imp = method_getImplementation(m); n.sg = psig(method_getTypeEncoding(m));
    }
    *e = n; return e;
}
static NSString *format(NSString *f, u32 *a) {       /* stringWithFormat: with 32-bit arguments */
    NSMutableString *r = [NSMutableString string]; NSUInteger n = [f length], i = 0;
    while (i < n) {
        NSUInteger j = i; while (j < n && [f characterAtIndex:j] != '%') j++;
        if (j > i) [r appendString:[f substringWithRange:NSMakeRange(i, j - i)]];
        if (j >= n) break;
        i = j++; int ll = 0; unichar c = 0; for (; j < n; j++) { c = [f characterAtIndex:j]; if (c == 'l' || c == 'q') { ll++; if (c == 'q') ll = 2; } else if (!(c == 'h' || (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '+' || c == ' ' || c == '#')) break; }
        NSString *s = [f substringWithRange:NSMakeRange(i, j + 1 - i)]; i = j + 1;
        if (ll == 1) s = [s stringByReplacingOccurrencesOfString:@"l" withString:@""];   /* long is 32 bits there */
        switch (c) { case '%': [r appendString:@"%"]; break;
        case '@': [r appendFormat:s, o_of(*a++)]; break; case 'C': [r appendFormat:s, (int)*a++]; break; case 's': [r appendFormat:s, mem + *a++]; break; case 'p': [r appendFormat:@"0x%x", *a++]; break;
        case 'f': case 'g': case 'e': case 'G': case 'E': [r appendFormat:s, D(a)]; a += 2; break;
        default: if (ll >= 2) { [r appendFormat:s, *(long long *)a]; a += 2; } else [r appendFormat:s, (int)*a++]; }
    }
    return r;
}
static int variadic(id o, SEL s, u32 *a, id *out) {
    static SEL aw, dw, sw, ss; if (!aw) { aw = @selector(arrayWithObjects:); dw = @selector(dictionaryWithObjectsAndKeys:); sw = @selector(stringWithFormat:); ss = @selector(setWithObjects:); }
    if (s == sw) { *out = [(Class)o stringWithString:format(o_of(a[0]), a + 1)]; return 1; }
    if (s != aw && s != dw && s != ss) return 0;
    NSMutableArray *v = [NSMutableArray array], *k = [NSMutableArray array];
    for (int i = 0; a[i]; i++) [s == dw && (i & 1) ? k : v addObject:o_of(a[i])];
    *out = s == aw ? [(Class)o arrayWithArray:v] : s == ss ? [(Class)o setWithArray:v] : [(Class)o dictionaryWithObjects:v forKeys:k]; return 1;
}
@interface Pixels : NSObject { @public u32 at; } @end     /* frees the pixels with their image */
@implementation Pixels - (void)dealloc { gfree(at); [super dealloc]; } @end
static void message(x86 *c, id o, Class cls, u32 gsel, u32 *a, u32 sret) {   /* a: the arguments after the selector */
    ent *e = find(cls, gsel);
    if (!e) fail("the app needs it, so it cannot go on");
    if (e->pc) { c->jump = e->pc; return; }
    static SEL dealloc; if (!dealloc) dealloc = sel_registerName("dealloc");
    ent n = *e; sig *sg = n.sg; const char *nm = sel_getName(n.sel);           /* a copy: the call can reuse the cache slot */
    if (trace) fprintf(stderr, "%c[%s %s]\n", object_isClass(o) ? '+' : '-', class_getName(cls), nm);
    c->pop = sret ? 4 : 0;
    id v; if (object_isClass(o) && variadic(o, n.sel, a, &v)) { c->r[0] = h_of(v); return; }
    static SEL planes; if (!planes) planes = @selector(initWithBitmapDataPlanes:pixelsWide:pixelsHigh:bitsPerSample:samplesPerPixel:hasAlpha:isPlanar:colorSpaceName:bytesPerRow:bitsPerPixel:);
    unsigned char *plane[5] = { 0 }; u32 pixels = 0; double out[8]; u32 outp[8]; int nout = 0;
    L x[NI] = { (L)o, (L)n.sel }, s[8] = { 0 }; double d[8] = { 0 }; int ni = 2, nd = 0, ns = 0;
#define PUTI(w) do { L w_ = (L)(w); if (ni < NI) x[ni++] = w_; else if (ns < 8) s[ns++] = w_; else fail("too many arguments for %s", nm); } while (0)
#define PUTD(w) do { double w_ = (w); if (nd < 8) d[nd++] = w_; else fail("too many floating-point arguments for %s", nm); } while (0)
    if (n.sel == planes) {                           /* pointers of 32 bits; and the app must reach the pixels, so they are in its memory */
        for (int k = 0; a[0] && k < 5 && (!k || a[6]); k++) { u32 q = G(a[0] + 4 * k); plane[k] = q ? mem + q : 0; }
        if (!plane[0] && !a[6] && (int)a[1] > 0 && (int)a[2] > 0) { if (!a[8]) a[8] = (a[1] * (a[9] ? a[9] : a[3] * a[4]) + 7) / 8; pixels = galloc(a[8] * a[2]); memset(mem + pixels, 0, a[8] * a[2]); plane[0] = mem + pixels; }
        PUTI(plane); a++; }
    for (int i = n.sel == planes ? 3 : 2; i < sg->n; i++) { typ t = sg->a[i]; switch (t.k) {
        case 'P': if (*a) { if (nout == 8) fail("too many results of %s", nm); outp[nout] = *a; out[nout] = F(mem + *a); PUTI(&out[nout]); nout++; } else PUTI(0); a++; break;
        case '@': PUTI(o_of(*a++)); break; case ':': PUTI(s_of(*a++)); break; case 'p': PUTI(*a ? mem + *a : 0); a++; break;
        case 'c': PUTI((int8_t)*a++); break; case 's': PUTI((int16_t)*a++); break; case 'S': PUTI((uint16_t)*a++); break;
        case 'i': PUTI((int32_t)*a++); break; case 'I': PUTI(*a++); break;
        case 'q': PUTI(widen(*a++)); break; case 'Q': PUTI(*a == INT32_MAX ? INT64_MAX : (L)*a); a++; break;
        case 'f': { double w = 0; F(&w) = F(a); a++; PUTD(w); break; }
        case 'd': if (isdouble(nm, i)) { PUTD(D(a)); a += 2; } else { PUTD(F(a)); a++; } break;
        case 'N': for (int k = 0; k < t.n; k++) { PUTI(*a == INT32_MAX ? INT64_MAX : (L)*a); a++; } break;
        case 'R':
#ifndef __aarch64__
            if (t.n > 2) { for (int k = 0; k < t.n; k++) { double w = F(a); a++; if (ns < 8) memcpy(&s[ns++], &w, 8); else fail("stack"); } break; }
#endif
            if (nd + t.n > 8) fail("floating-point structs of %s", nm);
            for (int k = 0; k < t.n; k++) { PUTD(F(a)); a++; } break;
        default: fail("argument type %c of %s", t.k, nm); } }
    switch (sg->ret.k) {
    case 'd': x86_ret_st(c, ((double (*)(XT, DT, ST))n.imp)(XS, DS, SS)); break;
    case 'f': x86_ret_st(c, ((float (*)(XT, DT, ST))n.imp)(XS, DS, SS)); break;
    case 'N': { if (sg->ret.n != 2) fail("result of %s", nm); N2 r = ((N2 (*)(XT, DT, ST))n.imp)(XS, DS, SS); c->r[0] = narrow(r.a); c->r[2] = narrow(r.b); break; }
    case 'R': if (sg->ret.n == 2) { R2 r = ((R2 (*)(XT, DT, ST))n.imp)(XS, DS, SS); F(&c->r[0]) = r.v[0]; F(&c->r[2]) = r.v[1]; }
        else if (sg->ret.n == 4 && sret) {
#ifdef __aarch64__
            R4 r = ((R4 (*)(XT, DT, ST))n.imp)(XS, DS, SS);
#else                                                /* the hidden result pointer takes one integer register */
            if (ni > 5) fail("too many arguments for %s", nm);
            R4 r = ((R4 (*)(L, L, L, L, L, DT, ST))n.imp)(x[0], x[1], x[2], x[3], x[4], DS, SS);
#endif
            float *f = (float *)(mem + sret); f[0] = r.a; f[1] = r.b; f[2] = r.c; f[3] = r.d; c->r[0] = sret; }
        else fail("result of %s", nm); break;
    default: { L r = ((L (*)(XT, DT, ST))n.imp)(XS, DS, SS); switch (sg->ret.k) {
        case 'v': break; case '@': c->r[0] = h_of((id)r); break; case ':': c->r[0] = g_sel((SEL)r); break; case 'c': c->r[0] = (int8_t)r; break; case 's': c->r[0] = (int16_t)r; break; case 'S': c->r[0] = (uint16_t)r; break;
        case 'i': case 'I': c->r[0] = r; break; case 'q': case 'Q': c->r[0] = narrow(r); break;
        case 'p': c->r[0] = ptr_out(r); if (r && !c->r[0]) { if (method_getTypeEncoding(class_getInstanceMethod(cls, n.sel))[0] == '^' && (uint64_t)r >> 16) fail("%s returns a pointer the app cannot use", nm); c->r[0] = (uint64_t)r >> 16 ? gstr((char *)r) : r; } break;   /* ponytail: the copy of a C string is never freed */
        default: fail("result type %c of %s", sg->ret.k, nm); } } }
    for (int i = 0; i < nout; i++) F(mem + outp[i]) = out[i];
    if (pixels) { if (c->r[0]) { Pixels *k = [Pixels new]; k->at = pixels; objc_setAssociatedObject(o_of(c->r[0]), &planes, k, OBJC_ASSOCIATION_RETAIN); [k release]; } else gfree(pixels); }
    if (n.sel == dealloc) h_drop(o);
}
#define N(f) static void n_##f(x86 *c, u32 *a)
N(msgSend) { id o = o_of(a[0]); if (!o) { c->r[0] = c->r[2] = 0; return; } message(c, o, object_getClass(o), a[1], a + 2, 0); }
N(msgSend_fpret) { id o = o_of(a[0]); if (!o) { x86_ret_st(c, 0); return; } message(c, o, object_getClass(o), a[1], a + 2, 0); }
N(msgSend_stret) { id o = o_of(a[1]); if (!o) { memset(mem + a[0], 0, 16); c->pop = 4; return; } message(c, o, object_getClass(o), a[2], a + 3, a[0]); }   /* ponytail: assumes 16 bytes, an NSRect */
N(msgSendSuper) { u32 s = a[0]; a[0] = G(s); message(c, o_of(a[0]), (Class)o_of(G(s + 4)), a[1], a + 2, 0); }   /* the app's method expects self, not the pair */

/* ---- a framework calls a method of the app ---- */
static u32 guest(u32 pc, int n, const u32 *args) {
    u32 sp = cpu.r[4]; cpu.r[4] = (sp - 4 * n) & ~15u; if (cpu.r[4] < MEMSZ - STACK + 0x10000) fail("the app's stack is full");
    memcpy(mem + cpu.r[4], args, 4 * n); x86_call(&cpu, pc); cpu.r[4] = sp; return cpu.r[0];
}
static sig *enter(L *x, double *d, L *s) {
    id o = (id)x[0]; SEL sel = (SEL)x[1]; int meta = object_isClass(o); const char *ty = 0; u32 pc = 0;
    for (Class k = object_getClass(o); k && !pc; k = class_getSuperclass(k)) for (int i = 0; i < ngc; i++) if ((meta ? object_getClass((id)gc[i].real) : gc[i].real) == k) pc = gmethod(&gc[i], meta, sel, &ty);
    if (!pc) fail("no method %s", sel_getName(sel));
    if (trace) fprintf(stderr, "app: %c[%s %s]\n", meta ? '+' : '-', object_getClassName(o), sel_getName(sel));
    static map sigs; static sig *all[4096]; static int nall; slot *q = mget(&sigs, ty); if (!q) { if (nall == 4096) fail("too many methods"); all[nall] = psig(ty); mput(&sigs, ty, nall++); q = mget(&sigs, ty); }
    sig *sg = all[q->v]; u32 a[64] = { h_of(o), g_sel(sel) }; int n = 2, ni = 2, nd = 0, ns = 0;
#define GETI (ni < NI ? x[ni++] : ns < 8 ? s[ns++] : (fail("too many arguments"), 0))
#define GETD (nd < 8 ? d[nd++] : (fail("too many floating-point arguments"), 0.0))
    for (int i = 2; i < sg->n; i++) { typ t = sg->a[i]; switch (t.k) {
        case '@': a[n++] = h_of((id)GETI); break; case ':': a[n++] = g_sel((SEL)GETI); break; case 'p': case 'P': { L p = GETI; a[n] = ptr_out(p); if (p && !a[n]) fail("%s gets a pointer the app cannot use", sel_getName(sel)); n++; break; }
        case 'c': a[n++] = (int8_t)GETI; break; case 's': a[n++] = (int16_t)GETI; break; case 'S': a[n++] = (uint16_t)GETI; break; case 'i': case 'I': a[n++] = narrow(GETI); break;
        case 'f': F(&a[n]) = GETD; n++; break; case 'd': D(&a[n]) = GETD; n += 2; break;
        case 'N': for (int k = 0; k < t.n; k++) a[n++] = narrow(GETI); break;
        case 'R': for (int k = 0; k < t.n; k++) { double w;
#ifndef __aarch64__
            if (t.n > 2) { if (ns >= 8) fail("stack"); memcpy(&w, &s[ns++], 8); } else
#endif
            w = GETD; F(&a[n]) = w; n++; } break;
        default: fail("argument type %c of %s", t.k, sel_getName(sel)); } }
    guest(pc, n, a); return sg;
}
static L imp_int(XP, DP, L s0, L s1, L s2, L s3, L s4, L s5, L s6, L s7) {
    L x[] = XL, s[] = { s0, s1, s2, s3, s4, s5, s6, s7 }; double d[] = { d0, d1, d2, d3, d4, d5, d6, d7 };
    sig *g = enter(x, d, s); u32 r = cpu.r[0];
    switch (g->ret.k) { case 'v': return 0; case '@': return (L)o_of(r); case ':': return (L)s_of(r); case 'c': return (int8_t)r; case 's': return (int16_t)r; case 'S': return (uint16_t)r; case 'i': return widen(r); case 'I': return r; case 'p': case 'P': return r ? (L)(mem + r) : 0; }
    fail("result type %c of %s", g->ret.k, sel_getName((SEL)x[1])); return 0;
}
static double imp_dbl(XP, DP, L s0, L s1, L s2, L s3, L s4, L s5, L s6, L s7) {
    L x[] = XL, s[] = { s0, s1, s2, s3, s4, s5, s6, s7 }; double d[] = { d0, d1, d2, d3, d4, d5, d6, d7 };
    enter(x, d, s); double v = cpu.st[cpu.top]; cpu.top = (cpu.top + 1) & 7; return v;
}
static R2 imp_r2(XP, DP, L s0, L s1, L s2, L s3, L s4, L s5, L s6, L s7) {
    L x[] = XL, s[] = { s0, s1, s2, s3, s4, s5, s6, s7 }; double d[] = { d0, d1, d2, d3, d4, d5, d6, d7 };
    enter(x, d, s); R2 r = { { F(&cpu.r[0]), F(&cpu.r[2]) } }; return r;
}
static void imp_dealloc(id o, SEL s) {               /* for classes of the app without a dealloc of their own */
    Class k = gclass_of(object_getClass(o))->real; while (gclass_of(k)) k = class_getSuperclass(k);
    IMP f = class_getMethodImplementation(k, s); h_drop(o); ((void (*)(id, SEL))f)(o, s);
}
static void imp_setvalue(id o, SEL s, id v, NSString *key) {   /* nib outlets: the variable is in guest memory */
    NSString *setter = [NSString stringWithFormat:@"set%@%@:", [[key substringToIndex:1] uppercaseString], [key substringFromIndex:1]];
    Class k = object_getClass(o);
    if (![o respondsToSelector:NSSelectorFromString(setter)]) for (gclass *g; (g = gclass_of(k)); k = class_getSuperclass(g->real)) if (g->ivars)
        for (u32 i = 0, n = G(g->ivars); i < n; i++) { u32 iv = g->ivars + 4 + 12 * i; if (mem[G(iv + 4)] == '@' && !strcmp((char *)mem + G(iv), [key UTF8String])) { G(h_of(o) + G(iv + 8)) = h_of([v retain]); return; } }
    for (k = object_getClass(o); gclass_of(k);) k = class_getSuperclass(gclass_of(k)->real);
    ((void (*)(id, SEL, id, NSString *))class_getMethodImplementation(k, s))(o, s, v, key);
}
static void encoding(const char *t, char *o) {       /* the 64-bit form of a 32-bit method encoding */
    for (; *t; t++) if (*t == '{') { if (!strncmp(t, "{_NSRect", 8)) o += sprintf(o, "{CGRect={CGPoint=dd}{CGSize=dd}}"); else if (!strncmp(t, "{_NSPoint", 9)) o += sprintf(o, "{CGPoint=dd}"); else if (!strncmp(t, "{_NSSize", 8)) o += sprintf(o, "{CGSize=dd}"); else if (!strncmp(t, "{_NSRange", 9)) o += sprintf(o, "{_NSRange=QQ}"); else { const char *e = skip(t); memcpy(o, t, e - t); o += e - t; } t = skip(t) - 1; }
        else if (*t == '^') { const char *e = skip(t); o += sprintf(o, "^v"); t = e - 1; }
        else if (*t == '-' || (*t >= '0' && *t <= '9')) continue; else *o++ = *t == 'f' ? 'd' : *t == 'i' || *t == 'l' ? 'q' : *t == 'I' || *t == 'L' ? 'Q' : *t;
    *o = 0;
}
static void add_methods(Class c, u32 cls) {
    u32 l = G(cls + 28); if (!l) return; char e[512];
    for (u32 i = 0, n = G(l + 4); i < n; i++) { u32 m = l + 8 + 12 * i; const char *t = (char *)mem + G(m + 4); typ r; ptype(t, &r); encoding(t, e);
        class_addMethod(c, s_of(G(m)), r.k == 'd' || r.k == 'f' ? (IMP)imp_dbl : r.k == 'R' && r.n == 2 ? (IMP)imp_r2 : (IMP)imp_int, strdup(e));   /* the runtime keeps the string */ }
}
static BOOL imp_no(id o, SEL s) { return NO; }        /* the app takes points for pixels: no OpenGL surface at the scale of a Retina screen */
static void setter_name(const char *iv, char *o, size_t n) { snprintf(o, n, "set%s:", iv); if (o[3] >= 'a' && o[3] <= 'z') o[3] -= 32; }
static void imp_outlet(id o, SEL s, id v) {          /* set<Variable>: for a variable without a method: newer AppKits connect outlets only so */
    char e[256]; for (Class k = object_getClass(o); (k = gclass_of(k) ? gclass_of(k)->real : 0); k = class_getSuperclass(k)) { u32 l = gclass_of(k)->ivars; if (!l) continue;
        for (u32 i = 0, n = G(l); i < n; i++) { u32 iv = l + 4 + 12 * i; if (mem[G(iv + 4)] != '@') continue; setter_name((char *)mem + G(iv), e, sizeof e); if (!strcmp(e, sel_getName(s))) { G(h_of(o) + G(iv + 8)) = h_of([v retain]); return; } } }
}
static void add_outlets(Class c, u32 l) {
    char e[256]; if (l) for (u32 i = 0, n = G(l); i < n; i++) { u32 iv = l + 4 + 12 * i; if (mem[G(iv + 4)] != '@') continue; setter_name((char *)mem + G(iv), e, sizeof e);
        SEL s = sel_registerName(e); if (!class_getInstanceMethod(c, s)) class_addMethod(c, s, (IMP)imp_outlet, "v@:@"); }
}
static void objc_setup(u32 mods, u32 nmods, u32 refs, u32 nrefs, u32 crefs, u32 ncrefs) {
    u32 defs[256]; int nd = 0, left;
    for (u32 i = 0; i < nmods; i++) { u32 st = G(mods + 16 * i + 12); if (!st) continue; if (*(uint16_t *)(mem + st + 10)) fail("categories are not supported"); for (int k = 0; k < *(uint16_t *)(mem + st + 8); k++) { if (nd == 256) fail("too many classes"); defs[nd++] = G(st + 12 + 4 * k); } }
    for (u32 i = 0; i < nrefs; i++) { SEL s = s_of(G(refs + 4 * i)); slot *q = mget(&sels, s); if (q) G(refs + 4 * i) = q->v; else mput(&sels, s, G(refs + 4 * i)); }
    for (left = nd; left;) { int before = left;
        for (int i = 0; i < nd; i++) { u32 k = defs[i]; if (!k) continue;       /* {isa, super, name, version, info, size, ivars, methods, ...} */
            const char *name = (char *)mem + G(k + 8), *sup = (char *)mem + G(k + 4); int wait = 0; for (int j = 0; j < nd; j++) wait |= defs[j] && !strcmp((char *)mem + G(defs[j] + 8), sup);
            if (wait) continue;
            Class s = objc_getClass(sup), c = s ? objc_allocateClassPair(s, name, 0) : 0; if (!c) fail("cannot create class %s : %s", name, sup);
            gclass *g = &gc[ngc++]; g->real = c; g->cls = k; g->size = G(k + 20); g->ivars = G(k + 24);
            add_methods(c, k); add_methods(object_getClass((id)c), G(k));
            if (!class_getInstanceMethod(c, sel_registerName("dealloc")) || !gmethod(g, 0, sel_registerName("dealloc"), 0)) if (!gclass_of(s)) class_addMethod(c, sel_registerName("dealloc"), (IMP)imp_dealloc, "v@:");
            if (!gclass_of(s)) class_addMethod(c, @selector(setValue:forKey:), (IMP)imp_setvalue, "v@:@@");
            if (!gclass_of(s) && [s isSubclassOfClass:objc_getClass("NSOpenGLView")]) class_addMethod(c, sel_registerName("wantsBestResolutionOpenGLSurface"), (IMP)imp_no, "c@:");
            add_outlets(c, g->ivars);
            objc_registerClassPair(c);
            G(k + 4) = h_of((id)s); G(G(k) + 4) = h_of((id)object_getClass((id)s)); defs[i] = 0; left--; }
        if (left == before) fail("classes with a circular superclass"); }
    for (u32 i = 0; i < ncrefs; i++) { const char *n = (char *)mem + G(crefs + 4 * i); Class c = objc_getClass(n); if (!c) fprintf(stderr, "oldmac: class %s does not exist\n", n); G(crefs + 4 * i) = h_of((id)c); }
}

/* ---- C functions ---- */
#define DA(i) D(&a[i])
#define FA(i) F(&a[i])
#define M1(f) N(f) { x86_ret_st(c, f(DA(0))); }
M1(cos) M1(sin) M1(exp) M1(tan) M1(floor) M1(acos) M1(cbrt)
N(pow) { x86_ret_st(c, pow(DA(0), DA(2))); } N(cosf) { x86_ret_st(c, cosf(FA(0))); } N(sinf) { x86_ret_st(c, sinf(FA(0))); }
N(new) { c->r[0] = galloc(a[0]); } N(free) { gfree(a[0]); }
N(oldtime) { c->r[0] = time(0); if (a[0]) G(a[0]) = c->r[0]; }
N(gettimeofday) { struct timeval t; gettimeofday(&t, 0); G(a[0]) = t.tv_sec; G(a[0] + 4) = t.tv_usec; c->r[0] = 0; }
N(mach) { uint64_t t = mach_absolute_time(); c->r[0] = t; c->r[2] = t >> 32; }
N(same64) { c->r[0] = a[0]; c->r[2] = a[1]; }        /* NanosecondsToAbsolute: ponytail: a 1:1 time base */
N(zero) { c->r[0] = 0; }
N(KLprop) { G(a[2]) = 0; c->r[0] = 0; }              /* no 'uchr' or 'KCHR' data: the app then uses the characters of the event */
N(rand) { c->r[0] = rand(); } N(srand) { srand(a[0]); }
N(NSLog) { NSLog(@"%@", format(o_of(a[0]), a + 1)); }
N(one) { c->r[0] = 1; }                              /* one display */
N(exit) { exit(a[0]); }
static u32 nsapp_cell;
N(NSApplicationMain) { extern int *_NSGetArgc(void); extern char ***_NSGetArgv(void); if (nsapp_cell) G(nsapp_cell) = h_of([NSApplication sharedApplication]); c->r[0] = NSApplicationMain(1, (const char **)*_NSGetArgv()); }
N(NSBeep) { NSBeep(); }
N(NSStringFromSelector) { c->r[0] = h_of(NSStringFromSelector(s_of(a[0]))); }
#define RECT(p) NSMakeRect(F(p), F((p) + 1), F((p) + 2), F((p) + 3))
N(NSPointInRect) { c->r[0] = NSPointInRect(NSMakePoint(FA(0), FA(1)), RECT(a + 2)); }
N(NSIsEmptyRect) { c->r[0] = NSIsEmptyRect(RECT(a)); }
N(NSIntersectionRect) { NSRect r = NSIntersectionRect(RECT(a + 1), RECT(a + 5)); float *f = (float *)(mem + a[0]); f[0] = r.origin.x; f[1] = r.origin.y; f[2] = r.size.width; f[3] = r.size.height; c->r[0] = a[0]; c->pop = 4; }
extern void glBegin(u32), glEnd(void), glBlendFunc(u32, u32), glClear(u32), glClearColor(float, float, float, float), glColor3f(float, float, float), glColorPointer(int, u32, int, const void *), glVertexPointer(int, u32, int, const void *), glDisable(u32), glEnable(u32),
    glDisableClientState(u32), glEnableClientState(u32), glDrawArrays(u32, int, int), glDrawElements(u32, int, u32, const void *), glLoadIdentity(void), glMatrixMode(u32), glMultMatrixd(const void *), glPopMatrix(void), glPushMatrix(void), glScalef(float, float, float),
    glTranslatef(float, float, float), glVertex2f(float, float), glVertex3f(float, float, float), glViewport(int, int, int, int), gluPerspective(double, double, double, double);
N(glBegin) { glBegin(a[0]); } N(glEnd) { glEnd(); } N(glBlendFunc) { glBlendFunc(a[0], a[1]); } N(glClear) { glClear(a[0]); } N(glClearColor) { glClearColor(FA(0), FA(1), FA(2), FA(3)); } N(glColor3f) { glColor3f(FA(0), FA(1), FA(2)); }
N(glColorPointer) { glColorPointer(a[0], a[1], a[2], mem + a[3]); } N(glVertexPointer) { glVertexPointer(a[0], a[1], a[2], mem + a[3]); } N(glDisable) { glDisable(a[0]); } N(glEnable) { glEnable(a[0]); }
N(glDisableClientState) { glDisableClientState(a[0]); } N(glEnableClientState) { glEnableClientState(a[0]); } N(glDrawArrays) { glDrawArrays(a[0], a[1], a[2]); } N(glDrawElements) { glDrawElements(a[0], a[1], a[2], mem + a[3]); }
N(glLoadIdentity) { glLoadIdentity(); } N(glMatrixMode) { glMatrixMode(a[0]); } N(glMultMatrixd) { glMultMatrixd(mem + a[0]); } N(glPopMatrix) { glPopMatrix(); } N(glPushMatrix) { glPushMatrix(); } N(glScalef) { glScalef(FA(0), FA(1), FA(2)); }
N(glTranslatef) { glTranslatef(FA(0), FA(1), FA(2)); } N(glVertex2f) { glVertex2f(FA(0), FA(1)); } N(glVertex3f) { glVertex3f(FA(0), FA(1), FA(2)); } N(glViewport) { glViewport(a[0], a[1], a[2], a[3]); } N(gluPerspective) { gluPerspective(DA(0), DA(2), DA(4), DA(6)); }
extern void glBindTexture(u32, u32), glTexCoord2f(float, float), glTexEnvi(u32, u32, int), glTexParameteri(u32, u32, int), glPixelStorei(u32, int), glRotatef(float, float, float, float), glFlush(void), glPushClientAttrib(u32), glPopClientAttrib(void), glGenTextures(int, void *),
    glDeleteTextures(int, const void *), glGetIntegerv(u32, void *), glReadPixels(int, int, int, int, u32, u32, void *), glTexImage2D(u32, int, int, int, int, int, u32, u32, const void *); extern int gluBuild2DMipmaps(u32, int, int, int, u32, u32, const void *);
#define PA(i) (a[i] ? mem + a[i] : 0)
N(glBindTexture) { glBindTexture(a[0], a[1]); } N(glTexCoord2f) { glTexCoord2f(FA(0), FA(1)); } N(glTexEnvi) { glTexEnvi(a[0], a[1], a[2]); } N(glTexParameteri) { glTexParameteri(a[0], a[1], a[2]); } N(glPixelStorei) { glPixelStorei(a[0], a[1]); }
N(glRotatef) { glRotatef(FA(0), FA(1), FA(2), FA(3)); } N(glFlush) { glFlush(); } N(glPushClientAttrib) { glPushClientAttrib(a[0]); } N(glPopClientAttrib) { glPopClientAttrib(); } N(glGenTextures) { glGenTextures(a[0], PA(1)); } N(glDeleteTextures) { glDeleteTextures(a[0], PA(1)); }
N(glGetIntegerv) { glGetIntegerv(a[0], PA(1)); } N(glReadPixels) { glReadPixels(a[0], a[1], a[2], a[3], a[4], a[5], PA(6)); } N(glTexImage2D) { glTexImage2D(a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7], PA(8)); } N(gluBuild2DMipmaps) { c->r[0] = gluBuild2DMipmaps(a[0], a[1], a[2], a[3], a[4], a[5], PA(6)); }
#define E(f) { "_" #f, n_##f }
static const struct { const char *n; x86_native f; } NAT[] = { E(cos), E(sin), E(exp), E(tan), E(floor), E(acos), E(cbrt), E(pow), E(cosf), E(sinf), {"_time", n_oldtime}, E(gettimeofday), E(exit), E(NSApplicationMain), E(NSBeep), E(NSStringFromSelector), E(NSPointInRect), E(NSIntersectionRect),
    E(glBegin), E(glEnd), E(glBlendFunc), E(glClear), E(glClearColor), E(glColor3f), E(glColorPointer), E(glVertexPointer), E(glDisable), E(glEnable), E(glDisableClientState), E(glEnableClientState), E(glDrawArrays), E(glDrawElements), E(glLoadIdentity), E(glMatrixMode), E(glMultMatrixd), E(glPopMatrix), E(glPushMatrix), E(glScalef), E(glTranslatef), E(glVertex2f), E(glVertex3f), E(glViewport), E(gluPerspective),
    E(glBindTexture), E(glTexCoord2f), E(glTexEnvi), E(glTexParameteri), E(glPixelStorei), E(glRotatef), E(glFlush), E(glPushClientAttrib), E(glPopClientAttrib), E(glGenTextures), E(glDeleteTextures), E(glGetIntegerv), E(glReadPixels), E(glTexImage2D), E(gluBuild2DMipmaps),
    E(rand), E(srand), E(NSLog), E(NSIsEmptyRect), {"_malloc", n_new}, {"_free", n_free}, {"_CGMainDisplayID", n_one}, {"_CGDisplayIDToOpenGLDisplayMask", n_one},
    {"_glLockArraysEXT", n_zero}, {"_glUnlockArraysEXT", n_zero}, {"__Znwm", n_new}, {"__Znam", n_new}, {"__ZdlPv", n_free}, {"__ZdaPv", n_free}, {"_mach_absolute_time", n_mach}, {"_NanosecondsToAbsolute", n_same64}, {"_KLGetCurrentKeyboardLayout", n_zero}, {"_KLGetKeyboardLayoutProperty", n_KLprop}, {"_LMGetKbdType", n_zero}, {"_KeyTranslate", n_zero}, {"_UCKeyTranslate", n_zero},
    {"_SetThemeCursor", n_zero}, {"_NSShowAnimationEffect", n_zero}, {"_atexit", n_zero}, {"___keymgr_dwarf2_register_sections", n_zero}, {"_objc_msgSend", n_msgSend}, {"_objc_msgSend_fpret", n_msgSend_fpret}, {"_objc_msgSend_stret", n_msgSend_stret}, {"_objc_msgSendSuper", n_msgSendSuper} };
static const char *stubname[4096]; static u32 stubaddr[4096]; static int nstub;
N(missing) { u32 at = G(c->r[4]) - 5, t = at + 5 + G(at + 1); for (int i = 0; i < nstub; i++) if (stubaddr[i] == t) fail("the app calls %s, which is not provided", stubname[i]); fail("a call to a function that is not provided"); }

static u32 datum(const char *n) {                    /* a variable of a framework, as a guest cell */
    u32 p = galloc(16); memset(mem + p, 0, 16);
    static const struct { const char *n; NSString *const *v; } s[] = { {"_NSFontAttributeName", &NSFontAttributeName}, {"_NSForegroundColorAttributeName", &NSForegroundColorAttributeName}, {"_NSEventTrackingRunLoopMode", &NSEventTrackingRunLoopMode}, {"_NSModalPanelRunLoopMode", &NSModalPanelRunLoopMode}, {"_NSDefaultRunLoopMode", &NSDefaultRunLoopMode}, {"_NSDragPboard", &NSDragPboard}, {"_NSCalibratedRGBColorSpace", &NSCalibratedRGBColorSpace}, {"_NSDeviceRGBColorSpace", &NSDeviceRGBColorSpace} };
    for (size_t i = 0; i < sizeof s / sizeof *s; i++) if (!strcmp(n, s[i].n)) { G(p) = h_of(*s[i].v); return p; }
    if (!strcmp(n, "_NSApp")) nsapp_cell = p; else if (strcmp(n, "_NSZeroPoint") && strcmp(n, "_NSZeroSize") && strcmp(n, "_NSZeroRect") && strcmp(n, "___gxx_personality_v0") && strcmp(n, "_errno") && strncmp(n, "_mach_init", 10) && strncmp(n, "__cthread", 9)) fprintf(stderr, "oldmac: variable %s does not exist\n", n);
    return p;
}
static u32 entry, allrefs, nallrefs; static int bundle;
static void load(const char *path) {
    int fd = open(path, O_RDONLY); off_t n = fd < 0 ? -1 : lseek(fd, 0, SEEK_END); if (n < 4096) fail("cannot read %s", path); lseek(fd, 0, SEEK_SET); uint8_t *all = file = malloc(n); if (read(fd, file, n) != n) fail("cannot read %s", path); close(fd);
#define BE(p) __builtin_bswap32(U(p))
    if (BE(file) == 0xcafebabe) { u32 k = BE(file + 4), i = 0; while (i < k && i < 16 && BE(file + 8 + 20 * i) != 7) i++; if (i == k || i == 16) fail("%s has no 32-bit Intel code", path); u32 o = BE(file + 16 + 20 * i), z = BE(file + 20 + 20 * i); if (o > n || z > n - o) fail("%s is damaged", path); file = all + o; n = z; }
    if (U(file) != 0xfeedface || U(file + 4) != 7) fail("%s has no 32-bit Intel code", path);
    mem = mmap(0, MEMSZ, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0); if (mem == MAP_FAILED) fail("no memory");
    u32 symoff = 0, stroff = 0, indoff = 0, nc = U(file + 16), nsyms = 0, slide = 0, rel[4] = { 0 }; uint8_t *p = file + 28, *end = file + n;
#define CMDS for (u32 i = (p = file + 28, 0); i < nc && p + 8 <= end && U(p + 4) >= 8; i++, p += U(p + 4))
    bundle = U(file + 12) == 8; if (bundle) slide = 0x10000;     /* a bundle starts at 0 */
    CMDS { if (U(p) == 1) { u32 va = U(p + 24) + slide, vs = U(p + 28), fo = U(p + 32), fs = U(p + 36); if (fo > n || fs > n - fo || va > MEMSZ / 2 || vs > MEMSZ / 2 || fs > vs) fail("%s is damaged", path); if (va >= 0x1000) { memcpy(mem + va, file + fo, fs); if (va < text_lo) text_lo = va; if (va + vs > heap) heap = va + vs; } }
        else if (U(p) == 2) symoff = U(p + 8), nsyms = U(p + 12), stroff = U(p + 16); else if (U(p) == 0xb) { indoff = U(p + 56); memcpy(rel, p + 64, 16); } }
    if (slide) for (int k = 0; k < 4; k += 2) for (u32 i = 0; i < rel[k + 1]; i++) {      /* external relocations, then local ones */
        if (rel[k] + 8 * i + 8 > n) fail("%s is damaged", path);
        u32 r0 = U(file + rel[k] + 8 * i), r1 = U(file + rel[k] + 8 * i + 4), at = (r0 & 0xffffff) + slide, ty = r0 >> 31 ? r0 >> 24 & 15 : r1 >> 28;
        if (ty) continue;                            /* the difference of two addresses, or the second half of one */
        if (r0 >> 31 ? r0 >> 30 & 1 : r1 >> 24 & 1) fail("a relative relocation at %#x", at);
        u32 v = slide; if (!(r0 >> 31) && r1 >> 27 & 1) { uint8_t *s = file + symoff + 12 * (r1 & 0xffffff); const char *sn = (char *)file + stroff + U(s); if ((s[4] & 0xe) == 0xe) v = U(s + 8) + slide; else if (!strcmp(sn, "___CFConstantStringClassReference")) v = 0; else fail("a pointer to %s", sn); }
        if (at >= heap) fail("%s is damaged", path); G(at) += v; }
    text_hi = heap; heap = (heap + 0xffff) & ~0xffffu; x86_init(text_lo, text_hi); cpu.r[4] = MEMSZ - 0x1000;
    u32 mods = 0, nmods = 0, refs = 0, nrefs = 0, crefs = 0, ncrefs = 0;
    CMDS if (U(p) == 1) for (u32 k = 0; k < U(p + 48); k++) {
        uint8_t *s = p + 56 + 68 * k; u32 a = U(s + 32) + slide, z = U(s + 36), ty = U(s + 56) & 255; char nm[17] = { 0 }; memcpy(nm, s, 16);
        if (!strcmp(nm, "__cfstring")) { cfstr = a; cfstr_end = a + z; for (u32 q = a; q < a + z; q += 16) G(q) = 0; }
        if (!strcmp(nm, "__module_info")) mods = a, nmods = z / 16; if (!strcmp(nm, "__message_refs")) refs = a, nrefs = z / 4; if (!strcmp(nm, "__cls_refs")) crefs = a, ncrefs = z / 4;
        if (!strcmp(nm, "__mod_init_func") && z) fail("static constructors are not supported");
        u32 step = ty == 8 ? U(s + 64) : ty == 6 ? 4 : 0;           /* function stubs; pointers to variables */
        for (u32 j = 0; step && j < z / step; j++) { u32 x = U(file + indoff + 4 * (U(s + 60) + j)); if (x & 0xc0000000) continue; uint8_t *sy = file + symoff + 12 * x; const char *sn = (char *)file + stroff + U(sy);
            if ((sy[4] & 0xe) == 0xe) { u32 to = U(sy + 8) + slide; if (ty == 6) G(a + 4 * j) = to; else { mem[a + step * j] = 0xe9; G(a + step * j + 1) = to - (a + step * j + 5); } continue; }   /* the app's own */
            if (ty == 6) { G(a + 4 * j) = datum(sn); continue; }
            x86_native f = n_missing; for (size_t q = 0; q < sizeof NAT / sizeof *NAT; q++) if (!strcmp(sn, NAT[q].n)) f = NAT[q].f;
            if (f == n_missing && getenv("OLDMAC_CHECK")) printf("no function: %s\n", sn); if (nstub < 4096) stubname[nstub] = sn, stubaddr[nstub++] = a + j * step; x86_bind(a + j * step, f); }
    }
    for (u32 i = 0; i < nsyms; i++) { uint8_t *s = file + symoff + 12 * i; if ((s[4] & 0xe) == 0xe && !(s[4] & 0xe0) && !strcmp((char *)file + stroff + U(s), "_main")) entry = U(s + 8); }
    if (!entry && !bundle) fail("no main function");           /* ponytail: needs the symbol table; a stripped app would need crt1's start code */
    allrefs = refs; nallrefs = nrefs; objc_setup(mods, nmods, refs, nrefs, crefs, ncrefs);
}
static void report(u32 refs, u32 n) {                /* OLDMAC_CHECK=1: what the app names and nothing provides */
    int k = objc_getClassList(0, 0); Class *c = calloc(k, sizeof *c); k = objc_getClassList(c, k);
    for (u32 i = 0; i < n; i++) { SEL s = s_of(G(refs + 4 * i)); int ok = 0; for (int j = 0; j < k && !ok; j++) ok = class_getInstanceMethod(c[j], s) || class_getClassMethod(c[j], s); if (!ok) printf("no method: %s\n", sel_getName(s)); }
}
int main(int argc, char **argv) {
    trace = getenv("OLDMAC_TRACE") != 0;
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
#ifdef OLDMAC_NATIVE                                 /* on macOS this program is the app's executable; the old one is next to it */
    char old[4096]; snprintf(old, sizeof old, "%s.i386", argv[0]); if (!access(old, R_OK)) argv[0] = strdup(old);
#endif
    load(argv[0]);                                   /* the old program: Scion starts this one in its place (src/dyld.cpp) */
    if (getenv("OLDMAC_CHECK")) { report(allrefs, nallrefs); return 0; }
    [pool release];
    if (bundle) { extern int saver_main(void); return saver_main(); }
    u32 av = galloc(8); G(av) = gstr(argv[0]); G(av + 4) = 0; u32 a[2] = { 1, av };
    return guest(entry, 2, a);
}
