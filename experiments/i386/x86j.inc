/* Translates hot i386 code to arm64. Part of x86i.c, which decodes the instructions and runs all that is not translated.
 * A region is the code that direct jumps reach from a hot instruction. In a region the eight registers live in w2-w9 and
 * the SSE ones in v0-v7; x0 is the x86 state, x1 `mem`, w10-w17 and v16-v17 are free. A region ends with the address of
 * the instruction where the interpreter goes on: a call, a return, or an instruction that is not translated.
 * Flags: arm64's own flags hold those of the last instruction that set them (K_*). They also go to the state, in the
 * form of the interpreter, when something outside this straight line can read them. */
#include <libkern/OSCacheControl.h>
#include <pthread.h>
#include <stddef.h>
#include <sys/mman.h>
typedef insn *(*armcode)(x86 *, uint8_t *);
static armcode *arm; static uint32_t *out_, *o_; static uint32_t *at; static uint8_t *kind_of;   /* per instruction: its code; 1 in the region, 2 a target, 4 an entry */
enum { OUTSZ = 1 << 24, K_NONE = 0, K_SUB, K_ADD, K_LOG, K_FP };
#define W(v) (*o_++ = (v))
#define R(i) ((i) == NZ ? 31 : (i) + 2)
#define T0 10
#define T1 11
#define TA 16
#define RRR(op, d, n, m) W((op) | (m) << 16 | (n) << 5 | (d))
static void imm32(int d, uint32_t v) { if (v >> 16 == 0xffff) W(0x12800000 | (~v & 0xffff) << 5 | d); else { W(0x52800000 | (v & 0xffff) << 5 | d); if (v >> 16) W(0x72a00000 | (v >> 16) << 5 | d); } }
static void addi(int d, int n, uint32_t v) {         /* d = n + v, flags kept */
    if (n == 31) imm32(d, v); else if (v < 4096) W(0x11000000 | v << 10 | n << 5 | d); else if (-v < 4096) W(0x51000000 | -v << 10 | n << 5 | d); else { imm32(17, v); RRR(0x0b000000, d, n, 17); }
}
static int ea(insn *n) {                             /* the register that holds the address */
    int b = R(n->base); if (n->idx != NZ) { W(0x0b000000 | R(n->idx) << 16 | n->sh << 10 | b << 5 | TA); b = TA; }
    if (n->disp || b == 31) { addi(TA, b, n->disp); b = TA; } return b;
}
#define MEMOP(op, t, a) RRR(op, t, 1, a)             /* [x1, wa, uxtw] */
#define LDW 0xb8604800
#define STW 0xb8204800
#define LDB 0x38604800
#define STB 0x38204800
#define LDS 0xbc604800
#define STS 0xbc204800
#define LDD 0xfc604800
#define STD_ 0xfc204800
#define LDQ 0x3ce04800
#define STQ 0x3ca04800
#define ST0(t, field) W(0xb9000000 | offsetof(x86, field) / 4 << 10 | (t))
static int isjcc(int op) { return op >= O_JO && op <= O_JG; }
static int group(int op) { return op <= O_MOV_MI ? op / 5 : -1; }    /* the 32-bit ALU instructions: 0 add, or, adc, sbb, and, sub, xor, cmp, test, mov */
static int reads(int op) { int g = group(op); return isjcc(op) || g == 2 || g == 3 || op == O_SETCC_R || op == O_SETCC_M || op == O_CMOV_R || op == O_CMOV_M || (op >= O_INC_R && op <= O_DEC_M); }
static int sets(int op) { int g = group(op); return (g >= 0 && g != 9) || (op >= O_ADDB_RR && op <= O_TESTB_MI) || (op >= O_CMPW_MI && op <= O_CMPW_RR) || (op >= O_SHL_R && op <= O_SARC_R) || op == O_NEG_R || op == O_NEG_M || (op >= O_ucomsd_R && op <= O_ucomss_M); }
static int leaves(int op) { return op == O_CALL || op == O_CALL_R || op == O_CALL_M || op == O_RET || op == O_RETN || op == O_JMP_R || op == O_JMP_M || op == O_NATIVE || op == O_BAD; }
static int spoils(int op) { return (op >= O_minsd_R && op <= O_maxss_M) || (op >= O_CVTTSD2SI_R && op <= O_CVTTSS2SI_M); }    /* uses arm64's flags */
static insn *target(insn *n) {                       /* of a direct jump */
    if (!n->to) { if (n->imm < lo_ || n->imm >= hi_ || ncode + 8192 > cap) return 0; n->to = lookup(n->imm); } return n->to;
}
static int live(insn *n, int depth) {                /* can the flags be read before they are set? */
    for (int i = 0; i < 40; i++, n++) { if (reads(n->op)) return 1; if (sets(n->op) || leaves(n->op)) return 0; if (n->op == O_JMP || n->op == O_GOTO) { insn *t = target(n); return !t || depth > 3 || live(t, depth + 1); } }
    return 1;
}
/* arm64 condition for an x86 one: -1 none; 16 equal or unordered, 17 neither */
static int cond_of(int k, int cc) {
    static const int8_t sub[16] = { 6, 7, 3, 2, 0, 1, 9, 8, 4, 5, -1, -1, 11, 10, 13, 12 }, add[16] = { 6, 7, 2, 3, 0, 1, -1, -1, 4, 5, -1, -1, 11, 10, 13, 12 },
        log[16] = { -1, -1, -1, -1, 0, 1, 0, 1, 4, 5, -1, -1, 11, 10, 13, 12 }, fp[16] = { -1, -1, 11, 10, 16, 17, 13, 12, -1, -1, 6, 7, -1, -1, -1, -1 };
    return k == K_SUB ? sub[cc] : k == K_ADD ? add[cc] : k == K_LOG ? log[cc] : k == K_FP ? fp[cc] : -1;
}
static int usable(int k, insn *n) {                  /* can the translation of n read the flags of an instruction of kind k? */
    int g = group(n->op); if (isjcc(n->op)) return cond_of(k, n->op - O_JO) >= 0;
    if (g == 3) return k == K_SUB; if (g == 2) return k == K_ADD;
    if (n->op == O_SETCC_R || n->op == O_SETCC_M || n->op == O_CMOV_R || n->op == O_CMOV_M) { int c = cond_of(k, n->cc); return c >= 0 && c < 16; }
    return 0;
}
static int uses(insn *n, int k) {                    /* who reads the flags that n sets: 1 the translation, 2 the interpreter (they must be in the state) */
    int u = 0;
    for (n++;; n++) {
        if (kind_of[n - code] & 6) return u | (live(n, 0) ? 2 : 0);
        if (n->op == O_JMP || n->op == O_GOTO) { insn *t = target(n); return u | (!t || live(t, 0) ? 2 : 0); }
        if (reads(n->op)) { u |= usable(k, n) ? 1 : 2; if (isjcc(n->op)) { insn *t = target(n); if (!t || live(t, 0)) u |= 2; } }
        if (sets(n->op) || leaves(n->op)) return u;
        if (spoils(n->op) && live(n + 1, 0)) return u | 2;
    }
}
static void state(int fk, int a, int b) { ST0(a, fa); if (b >= 0) ST0(b, fb); if (fk) { imm32(17, fk); ST0(17, fk); } else ST0(31, fk); }
static int byte_in(int r, int t) { if (r < 4) return R(r); W(0x53003c00 | 8 << 16 | R(r & 3) << 5 | t); return t; }    /* t = the byte, above it rubbish for low ones */
static void byte_out(int r, int s) { W((r < 4 ? 0x33001c00 : 0x33181c00) | s << 5 | R(r & 3)); }
static void flags_log(int u, int v) { if (u & 1) RRR(0x6a000000, 31, v, v); if (u & 2) state(F_LOG, v, -1); }
#define SETS(k_) (u = uses(n, k = (k_)))

/* one instruction: its translation and the new kind of the flags, or 0: the interpreter runs it */
static int one(insn *n, int *kp) {
    int k = *kp, op = n->op, g = group(op), u;
    if (g >= 0) {                                    /* forms: RR RM MR RI MI */
        int f = op % 5, mem_d = f == 2 || f == 4, a, b, d = f == 1 ? R(n->reg) : R(n->rm), ad = 0;
        if (g == 9) switch (f) { case 0: RRR(0x2a0003e0, d, 0, R(n->reg)); return 1; case 1: MEMOP(LDW, d, ea(n)); return 1; case 2: MEMOP(STW, R(n->reg), ea(n)); return 1; case 3: imm32(d, n->imm); return 1; default: ad = ea(n); if (n->imm) imm32(T1, n->imm); MEMOP(STW, n->imm ? T1 : 31, ad); return 1; }
        if ((g == 2 || g == 3) && !usable(k, n)) return 0;
        SETS(g == 0 || g == 2 ? K_ADD : g == 3 || g == 5 || g == 7 ? K_SUB : K_LOG); if ((g == 2 || g == 3) && u & 2) return 0;
        if (g == 7 || g == 8) if (!u) { *kp = K_NONE; return 1; }
        if (f == 1) { b = T1; MEMOP(LDW, T1, ea(n)); a = d; } else if (mem_d) { ad = ea(n); MEMOP(LDW, T0, ad); a = d = T0; } else a = d;
        if (f == 0 || f == 2) b = R(n->reg);
        uint32_t im = n->imm; int isub = g == 5 || g == 7, small = f >= 3 && (g == 0 || isub) && !(u & 2) && (im < 4096 || (-im < 4096 && !(u & 1)));
        if (f >= 3 && !small) { if (im) imm32(b = T1, im); else b = 31; }
        if (u & 2 && (g == 0 || isub)) state(isub ? F_SUB : F_ADD, a, b);
        int s = (u & 1) << 29, to = g == 7 || g == 8 ? 31 : d;
        if (small) { int neg = im >= 4096; if (neg) im = -im; W((isub ^ neg ? 0x51000000 : 0x11000000) | s | im << 10 | a << 5 | (to == 31 && !s ? T1 : to)); }
        else switch (g) { case 0: RRR(0x0b000000 | s, to, a, b); break; case 5: case 7: RRR(0x4b000000 | s, to, a, b); break; case 2: RRR(0x1a000000 | s, to, a, b); break; case 3: RRR(0x5a000000 | s, to, a, b); break;
            default: if (to == 31 && u & 2) to = T1; RRR(g == 1 ? 0x2a000000 : g == 6 ? 0x4a000000 : u & 1 ? 0x6a000000 : 0x0a000000, to, a, b); if (g == 1 || g == 6) flags_log(u, to); else if (u & 2) state(F_LOG, to, -1); }
        if (mem_d && g != 7 && g != 8) MEMOP(STW, d, ad);
        *kp = u & 1 ? k : K_NONE; return 1; }
    if (isjcc(op)) return 0;                         /* the caller does these */
    if (op >= O_ADDB_RR && op <= O_MOVB_MI) {
        int h = (op - O_ADDB_RR) / 5, f = (op - O_ADDB_RR) % 5, a, b, ad;      /* add or and sub xor cmp test mov */
        if (h == 7) switch (f) { case 0: byte_out(n->rm, byte_in(n->reg, T0)); return 1; case 1: MEMOP(LDB, T0, ea(n)); byte_out(n->reg, T0); return 1; case 2: ad = ea(n); MEMOP(STB, byte_in(n->reg, T0), ad); return 1; case 3: imm32(T0, n->imm & 255); byte_out(n->rm, T0); return 1; default: ad = ea(n); imm32(T0, n->imm & 255); MEMOP(STB, T0, ad); return 1; }
        if (h != 5 && h != 6) return 0;
        SETS(h == 5 ? K_SUB : K_LOG); if (!u) { *kp = K_NONE; return 1; }
        if (f == 2 || f == 4) { a = T0; MEMOP(LDB, T0, ea(n)); } else a = byte_in(f == 1 ? n->reg : n->rm, T0);
        if (f == 0 || f == 2) b = byte_in(n->reg, T1); else if (f == 1) { b = T1; MEMOP(LDB, T1, ea(n)); } else imm32(b = T1, n->imm & 255);
        W(0x53081c00 | a << 5 | T0); W(0x53081c00 | b << 5 | T1);             /* to the top byte */
        if (h == 5) { if (u & 2) state(F_SUB, T0, T1); if (u & 1) RRR(0x6b000000, 31, T0, T1); } else { RRR(0x0a000000, T0, T0, T1); flags_log(u, T0); }
        *kp = u & 1 ? k : K_NONE; return 1; }
    int d = R(n->reg), m = R(n->rm), v = n->reg, w = n->rm;
#define NOFLAGS *kp = k = K_NONE
    switch (op) {
    case O_NOP: return 1;
    case O_LEA: { int b = R(n->base); if (n->idx == NZ) { if (b == 31 || n->disp) addi(d, b, n->disp); else RRR(0x2a0003e0, d, 0, b); } else { W(0x0b000000 | R(n->idx) << 16 | n->sh << 10 | b << 5 | (n->disp ? TA : d)); if (n->disp) addi(d, TA, n->disp); } return 1; }
    case O_MOVZB_R: { int s = byte_in(n->rm, T0); W(0x53001c00 | s << 5 | d); return 1; } case O_MOVZB_M: MEMOP(LDB, d, ea(n)); return 1;
    case O_MOVSB_R: { int s = byte_in(n->rm, T0); W(0x13001c00 | s << 5 | d); return 1; } case O_MOVSB_M: MEMOP(0x38e04800, d, ea(n)); return 1;
    case O_MOVZW_R: W(0x53003c00 | m << 5 | d); return 1; case O_MOVZW_M: MEMOP(0x78604800, d, ea(n)); return 1; case O_MOVSW_R: W(0x13003c00 | m << 5 | d); return 1; case O_MOVSW_M: MEMOP(0x78e04800, d, ea(n)); return 1;
    case O_PUSH_R: RRR(0x2a0003e0, T0, 0, m); addi(R(4), R(4), -4); MEMOP(STW, T0, R(4)); return 1; case O_PUSH_I: imm32(T0, n->imm); addi(R(4), R(4), -4); MEMOP(STW, T0, R(4)); return 1;
    case O_PUSH_M: MEMOP(LDW, T0, ea(n)); addi(R(4), R(4), -4); MEMOP(STW, T0, R(4)); return 1; case O_POP_R: MEMOP(LDW, T0, R(4)); addi(R(4), R(4), 4); RRR(0x2a0003e0, m, 0, T0); return 1;
    case O_LEAVE: MEMOP(LDW, T0, R(5)); addi(R(4), R(5), 4); RRR(0x2a0003e0, R(5), 0, T0); return 1;
    case O_INC_R: case O_DEC_R: if (live(n + 1, 0)) return 0; addi(m, m, op == O_INC_R ? 1 : -1); NOFLAGS; return 1;
    case O_SHL_R: case O_SHR_R: case O_SAR_R: { int s = n->imm & 31; SETS(K_LOG); W((op == O_SHL_R ? 0x53000000 | ((32 - s) & 31) << 16 | (31 - s) << 10 : (op == O_SHR_R ? 0x53007c00 : 0x13007c00) | s << 16) | m << 5 | m); flags_log(u, m); *kp = u & 1 ? k : K_NONE; return 1; }
    case O_SHLC_R: case O_SHRC_R: case O_SARC_R: SETS(K_LOG); RRR(op == O_SHLC_R ? 0x1ac02000 : op == O_SHRC_R ? 0x1ac02400 : 0x1ac02800, m, m, R(1)); flags_log(u, m); *kp = u & 1 ? k : K_NONE; return 1;
    case O_IMUL_RR: RRR(0x1b007c00, d, d, m); return 1; case O_IMUL_RM: MEMOP(LDW, T0, ea(n)); RRR(0x1b007c00, d, d, T0); return 1;
    case O_IMUL_RRI: imm32(T1, n->imm); RRR(0x1b007c00, d, m, T1); return 1; case O_IMUL_RMI: MEMOP(LDW, T0, ea(n)); imm32(T1, n->imm); RRR(0x1b007c00, d, T0, T1); return 1;
    case O_IMUL1_R: case O_MUL_R: RRR(op == O_MUL_R ? 0x9ba07c00 : 0x9b207c00, T0, R(0), m); RRR(0x2a0003e0, R(0), 0, T0); W(0xd360fc00 | T0 << 5 | R(2)); return 1;
    case O_NOT_R: RRR(0x2a2003e0, m, 0, m); return 1;
    case O_NEG_R: SETS(K_SUB); if (u & 2) state(F_SUB, 31, m); RRR(0x4b000000 | (u & 1) << 29, m, 31, m); *kp = u & 1 ? k : K_NONE; return 1;
    case O_CDQ: W(0x13007c00 | 31 << 16 | R(0) << 5 | R(2)); return 1; case O_CWDE: W(0x13003c00 | R(0) << 5 | R(0)); return 1;
    case O_SETCC_R: case O_SETCC_M: { if (!usable(k, n)) return 0; W(0x1a9f07e0 | (cond_of(k, n->cc) ^ 1) << 12 | T0); if (op == O_SETCC_R) byte_out(n->rm, T0); else MEMOP(STB, T0, ea(n)); return 1; }
    case O_CMOV_R: case O_CMOV_M: { if (!usable(k, n)) return 0; if (op == O_CMOV_M) MEMOP(LDW, m = T0, ea(n)); W(0x1a800000 | d << 16 | cond_of(k, n->cc) << 12 | m << 5 | d); return 1; }
    case O_MOVSD_RR: W(0x6e080400 | w << 5 | v); return 1; case O_MOVSD_RM: case O_MOVQ_XM: MEMOP(LDD, v, ea(n)); return 1; case O_MOVSD_MR: case O_MOVQ_MX: MEMOP(STD_, v, ea(n)); return 1;
    case O_MOVSS_RR: W(0x6e040400 | w << 5 | v); return 1; case O_MOVSS_RM: case O_MOVD_XM: MEMOP(LDS, v, ea(n)); return 1; case O_MOVSS_MR: case O_MOVD_MX: MEMOP(STS, v, ea(n)); return 1;
    case O_MOVAPS_RR: RRR(0x4ea01c00, v, w, w); return 1; case O_MOVAPS_RM: MEMOP(LDQ, v, ea(n)); return 1; case O_MOVAPS_MR: MEMOP(STQ, v, ea(n)); return 1;
    case O_MOVD_XR: W(0x1e270000 | m << 5 | v); return 1; case O_MOVD_RX: W(0x1e260000 | v << 5 | m); return 1;
#define AR(o, e) case O_##o##ss_M: MEMOP(LDS, w = 16, ea(n)); case O_##o##ss_R: RRR(e, 16, v, w); W(0x6e040400 | 16 << 5 | v); return 1; case O_##o##sd_M: MEMOP(LDD, w = 16, ea(n)); case O_##o##sd_R: RRR((e) | 0x400000, 16, v, w); W(0x6e080400 | 16 << 5 | v); return 1;
    AR(add, 0x1e202800) AR(sub, 0x1e203800) AR(mul, 0x1e200800) AR(div, 0x1e201800)
#define MM(o, x_, y_) case O_##o##ss_M: MEMOP(LDS, w = 16, ea(n)); case O_##o##ss_R: RRR(0x1e202000, 0, x_, y_); RRR(0x1e204c00, 16, v, w); W(0x6e040400 | 16 << 5 | v); NOFLAGS; return 1; \
    case O_##o##sd_M: MEMOP(LDD, w = 16, ea(n)); case O_##o##sd_R: RRR(0x1e602000, 0, x_, y_); RRR(0x1e604c00, 16, v, w); W(0x6e080400 | 16 << 5 | v); NOFLAGS; return 1;
    MM(min, v, w) MM(max, w, v)                      /* a < b ? a : b; b < a ? a : b */
    case O_sqrtss_M: MEMOP(LDS, w = 16, ea(n)); case O_sqrtss_R: W(0x1e21c000 | w << 5 | 16); W(0x6e040400 | 16 << 5 | v); return 1; case O_sqrtsd_M: MEMOP(LDD, w = 16, ea(n)); case O_sqrtsd_R: W(0x1e61c000 | w << 5 | 16); W(0x6e080400 | 16 << 5 | v); return 1;
    case O_ucomss_R: case O_ucomss_M: case O_ucomsd_R: case O_ucomsd_M: { int dbl = op == O_ucomsd_R || op == O_ucomsd_M; SETS(K_FP); if (u & 2) return 0; if (op == O_ucomss_M || op == O_ucomsd_M) MEMOP(dbl ? LDD : LDS, w = 16, ea(n)); RRR(dbl ? 0x1e602000 : 0x1e202000, 0, v, w); *kp = K_FP; return 1; }
#define LO(o, e) case O_##o##_M: MEMOP(LDQ, w = 16, ea(n)); case O_##o##_R: e; return 1;
    LO(PXOR, RRR(0x6e201c00, v, v, w)) LO(PAND, RRR(0x4e201c00, v, v, w)) LO(PANDN, RRR(0x4e601c00, v, w, v)) LO(POR, RRR(0x4ea01c00, v, v, w))
    case O_CVTSD2SS_M: MEMOP(LDD, w = 16, ea(n)); case O_CVTSD2SS_R: W(0x1e624000 | w << 5 | 16); W(0x6e040400 | 16 << 5 | v); return 1; case O_CVTSS2SD_M: MEMOP(LDS, w = 16, ea(n)); case O_CVTSS2SD_R: W(0x1e22c000 | w << 5 | 16); W(0x6e080400 | 16 << 5 | v); return 1;
    case O_CVTSI2SD_M: MEMOP(LDW, m = T0, ea(n)); case O_CVTSI2SD_R: W(0x1e620000 | m << 5 | 16); W(0x6e080400 | 16 << 5 | v); return 1; case O_CVTSI2SS_M: MEMOP(LDW, m = T0, ea(n)); case O_CVTSI2SS_R: W(0x1e220000 | m << 5 | 16); W(0x6e040400 | 16 << 5 | v); return 1;
    case O_CVTTSD2SI_M: case O_CVTTSD2SI_R: case O_CVTTSS2SI_M: case O_CVTTSS2SI_R: { int dbl = op == O_CVTTSD2SI_R || op == O_CVTTSD2SI_M; if (op == O_CVTTSD2SI_M || op == O_CVTTSS2SI_M) MEMOP(dbl ? LDD : LDS, w = 16, ea(n));
        W((dbl ? 0x9e780000 : 0x9e380000) | w << 5 | T0); W(0xeb20c000 | T0 << 16 | T0 << 5 | 31); W(0x52b00000 | T1); W(0x1a800000 | T1 << 16 | T0 << 5 | d);    /* outside 32 bits, or not a number: 0x80000000 */
        RRR(dbl ? 0x1e602000 : 0x1e202000, 0, w, w); W(0x1a800000 | T1 << 16 | 7 << 12 | d << 5 | d); NOFLAGS; return 1; }
    }
    return 0;
}

static void regs(int store) {
    for (int i = 0; i < 8; i += 2) W((store ? 0x29000000 : 0x29400000) | i << 15 | R(i + 1) << 10 | R(i));
    for (int i = 0; i < 8; i += 2) W((store ? 0xad000000 : 0xad400000) | (offsetof(x86, x) / 16 + i) << 15 | (i + 1) << 10 | i);
}
static void leave(insn *n) { uint64_t p = (uintptr_t)n; regs(1); W(0xd2800000 | (p & 0xffff) << 5); for (int i = 1; i < 4; i++) W(0xf2800000 | i << 21 | (p >> 16 * i & 0xffff) << 5); W(0xd65f03c0); }
static insn *far(uint32_t pc) { insn *n = &code[ncode++]; memset(n, 0, sizeof *n); n->op = O_JMP; n->base = n->idx = NZ; n->imm = pc; n->h = labels[O_JMP]; return n; }   /* for the interpreter: go to pc */

static void translate(insn *start) {
    enum { MAX = 6000 }; static insn *work[2 * MAX], *runs[MAX], *ents[MAX]; static struct { uint32_t *p; insn *t; int cond; } fix[4 * MAX];
    if (!arm) { arm = calloc(cap, sizeof *arm); at = calloc(cap, 4); kind_of = calloc(cap, 1); if (!getenv("OLDMAC_NOJIT")) out_ = mmap(0, OUTSZ, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANON | MAP_JIT, -1, 0); if (out_ == MAP_FAILED) out_ = 0; o_ = out_; }
    if (!out_ || arm[start - code] || leaves(start->op) || (uint8_t *)o_ > (uint8_t *)out_ + OUTSZ - 0x100000 || ncode + 4 * MAX > cap) return;   /* ponytail: full means that the rest stays interpreted */
    int nw = 0, nr = 0, ne = 0, nf = 0, count = 0; 
#define KIND(n) kind_of[(n) - code]
#define ENTRY(n) do { insn *e_ = (n); if (!(KIND(e_) & 4) && ne < MAX) { KIND(e_) |= 4; ents[ne++] = e_; } } while (0)
    /* 1. the region */
    work[nw++] = start; ENTRY(start);
    while (nw) {
        insn *n = work[--nw]; KIND(n) |= 2; if (KIND(n) & 1 || count > MAX / 2) continue;
        runs[nr++] = n;
        for (;; n++) {
            if (KIND(n) & 1) { KIND(n) |= 2; break; }
            KIND(n) |= 1; count++; insn *t;
            if (isjcc(n->op)) { if ((t = target(n)) && nw < 2 * MAX - 2) work[nw++] = t; continue; }
            if (n->op == O_JMP || n->op == O_GOTO) { if ((t = target(n)) && nw < 2 * MAX - 2) work[nw++] = t; break; }
            if (leaves(n->op)) { if (n->op <= O_CALL_M && n->op >= O_CALL && n->next < hi_ && ncode + 8192 < cap && (t = lookup(n->next)) && nw < 2 * MAX - 2) { work[nw++] = t; ENTRY(t); } break; }
        }
    }
    /* 2. its code */
    pthread_jit_write_protect_np(0); uint32_t *begin = o_;
    for (int i = 0; i < nr; i++) { int k = K_NONE;
        for (insn *n = runs[i];; n++) {
            if (n != runs[i] && at[n - code]) { fix[nf].p = o_; fix[nf].t = n; fix[nf++].cond = -1; W(0); break; }
            if (KIND(n) & 6) k = K_NONE;
            at[n - code] = o_ - out_ + 1;
            if (n->op == O_JMP || n->op == O_GOTO) { insn *t = target(n); if (!t) t = far(n->imm); fix[nf].p = o_; fix[nf].t = t; fix[nf++].cond = -1; W(0); break; }
            if (leaves(n->op)) { leave(n); break; }
            uint32_t *was = o_;
            if (isjcc(n->op) && usable(k, n)) { insn *t = target(n); if (!t) t = far(n->imm); int c = cond_of(k, n->op - O_JO);
                if (c == 17) { W(0x54000060); W(0x54000046); fix[nf].cond = -1; } else { if (c == 16) { fix[nf].p = o_; fix[nf].t = t; fix[nf++].cond = 0; W(0); c = 6; } fix[nf].cond = c; }    /* equal (b.eq +12), unordered (b.vs +8): not taken */
                fix[nf].p = o_; fix[nf++].t = t; W(0); }
            else if (!one(n, &k)) { o_ = was; leave(n); k = K_NONE; ENTRY(n + 1); }
        }
    }
    for (int i = 0; i < nf; i++) {                   /* jumps; those out of the region leave */
        insn *t = fix[i].t; uint32_t *to = o_; if (at[t - code]) to = out_ + at[t - code] - 1; else leave(t);
        int32_t d = to - fix[i].p; *fix[i].p = fix[i].cond < 0 ? 0x14000000 | (d & 0x3ffffff) : 0x54000000 | (d & 0x7ffff) << 5 | fix[i].cond;
    }
    for (int i = 0; i < ne; i++) { insn *n = ents[i]; uint32_t a = at[n - code]; if (!a || arm[n - code] || leaves(n->op)) continue;
        uint32_t *e = o_; regs(0); int32_t d = out_ + a - 1 - o_; W(0x14000000 | (d & 0x3ffffff)); if (out_[a - 1] == 0x29000000 + (R(1) << 10 | R(0))) { o_ = e; continue; }   /* it starts with leaving: no use */
        arm[n - code] = (armcode)e; n->h = labels[O_JIT]; }
    sys_icache_invalidate(begin, (o_ - begin) * 4); pthread_jit_write_protect_np(1);
    for (int i = 0; i < nr; i++) for (insn *n = runs[i]; KIND(n) || at[n - code]; n++) KIND(n) = 0, at[n - code] = 0;
    for (int i = 0; i < ne; i++) KIND(ents[i]) = 0, at[ents[i] - code] = 0;
    if (getenv("OLDMAC_TRACEJIT")) fprintf(stderr, "translated %#x: %d instructions, %d entries, %ld bytes\n", start->pc, count, ne, (long)(o_ - begin) * 4);
}
