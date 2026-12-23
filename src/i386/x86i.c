#include "x86i.h"
#include <math.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
uint8_t *mem;
#define NZ 8
enum { F_SUB, F_LOG, F_ADD, F_RAW };                 /* fa/fb: operands; F_LOG: fa=result; F_RAW: fa=bits */
enum { CF = 1, PF = 4, ZF = 0x40, SF = 0x80, OF = 0x800 };

#define ALU(X) X(ADD) X(OR) X(ADC) X(SBB) X(AND) X(SUB) X(XOR) X(CMP) X(TEST) X(MOV)
#define FORMS(X, o) X(o##_RR) X(o##_RM) X(o##_MR) X(o##_RI) X(o##_MI)
#define SSE2OP(X, o) X(o##sd_R) X(o##sd_M) X(o##ss_R) X(o##ss_M)
#define OPS(X) \
 FORMS(X,ADD) FORMS(X,OR) FORMS(X,ADC) FORMS(X,SBB) FORMS(X,AND) FORMS(X,SUB) FORMS(X,XOR) FORMS(X,CMP) FORMS(X,TEST) FORMS(X,MOV) \
 FORMS(X,ADDB) FORMS(X,ORB) FORMS(X,ANDB) FORMS(X,SUBB) FORMS(X,XORB) FORMS(X,CMPB) FORMS(X,TESTB) FORMS(X,MOVB) \
 X(CMPW_MI) X(CMPW_RI) X(CMPW_MR) X(CMPW_RM) X(CMPW_RR) X(MOVW_MR) X(MOVW_RM) X(MOVW_MI) X(MOVW_RR) X(MOVW_RI) \
 X(MOVZB_R) X(MOVZB_M) X(MOVSB_R) X(MOVSB_M) X(MOVZW_R) X(MOVZW_M) X(MOVSW_R) X(MOVSW_M) \
 X(LEA) X(PUSH_R) X(PUSH_I) X(PUSH_M) X(POP_R) X(INC_R) X(DEC_R) X(INC_M) X(DEC_M) \
 X(SHL_R) X(SHR_R) X(SAR_R) X(SHL_M) X(SHR_M) X(SAR_M) X(SHLC_R) X(SHRC_R) X(SARC_R) \
 X(IMUL_RR) X(IMUL_RM) X(IMUL_RRI) X(IMUL_RMI) X(NOT_R) X(NOT_M) X(NEG_R) X(NEG_M) X(MUL_R) X(MUL_M) X(IMUL1_R) X(IMUL1_M) \
 X(DIV_R) X(DIV_M) X(IDIV_R) X(IDIV_M) X(CDQ) X(CWDE) X(SETCC_R) X(SETCC_M) X(CMOV_R) X(CMOV_M) \
 X(CALL) X(CALL_R) X(CALL_M) X(RET) X(RETN) X(LEAVE) X(JMP) X(JMP_R) X(JMP_M) X(GOTO) X(NATIVE) X(NOP) X(STOSL) X(STOSB) X(MOVSL) X(MOVSBS) \
 X(JO) X(JNO) X(JB) X(JAE) X(JE) X(JNE) X(JBE) X(JA) X(JS) X(JNS) X(JP) X(JNP) X(JL) X(JGE) X(JLE) X(JG) \
 X(MOVSD_RR) X(MOVSD_RM) X(MOVSD_MR) X(MOVSS_RR) X(MOVSS_RM) X(MOVSS_MR) X(MOVAPS_RR) X(MOVAPS_RM) X(MOVAPS_MR) \
 X(MOVD_XR) X(MOVD_XM) X(MOVD_RX) X(MOVD_MX) X(MOVQ_XM) X(MOVQ_MX) X(MOVQ_XX) \
 SSE2OP(X,add) SSE2OP(X,sub) SSE2OP(X,mul) SSE2OP(X,div) SSE2OP(X,min) SSE2OP(X,max) SSE2OP(X,sqrt) SSE2OP(X,ucom) \
 X(PXOR_R) X(PXOR_M) X(PAND_R) X(PAND_M) X(PANDN_R) X(PANDN_M) X(POR_R) X(POR_M) \
 X(CVTSD2SS_R) X(CVTSD2SS_M) X(CVTSS2SD_R) X(CVTSS2SD_M) X(CVTSI2SD_R) X(CVTSI2SD_M) X(CVTSI2SS_R) X(CVTSI2SS_M) \
 X(CVTTSD2SI_R) X(CVTTSD2SI_M) X(CVTTSS2SI_R) X(CVTTSS2SI_M) \
 X(FLDL) X(FLDS) X(FSTL) X(FSTPL) X(FSTS) X(FSTPS) X(FLDZ) X(FLD1) X(FILDL) X(FILDLL) X(FLD_ST) X(FSTP_ST) X(FXCH) X(FCHS) X(FABS) X(JIT) X(BAD)
enum {
#define X(n) O_##n,
OPS(X)
#undef X
O_COUNT };

typedef struct insn { const void *h; uint8_t reg, rm, base, idx, sh, cc; uint16_t op; uint32_t disp, imm, pc, next, heat; struct insn *to; } insn;
static insn *code; static uint32_t ncode, cap = 1 << 18;
static insn **map; static uint32_t lo_, hi_;
static x86_native *natives; static const void *const *labels;

void x86_init(uint32_t lo, uint32_t hi) {
    lo_ = lo; hi_ = hi; map = calloc(hi - lo, sizeof *map); natives = calloc(hi - lo, sizeof *natives); code = malloc(cap * sizeof *code);
    x86_call(0, 0);
}
void x86_bind(uint32_t a, x86_native fn) { natives[a - lo_] = fn; }
static jmp_buf undecoded; static int decoding;         /* code that never runs may be data: the error waits until it runs */
static void die(const char *what, uint32_t pc) {
    if (decoding) longjmp(undecoded, 1);
    fprintf(stderr, "x86: %s at %#x:", what, pc);
    for (int i = 0; i < 10; i++) fprintf(stderr, " %02x", mem[pc + i]);
    fprintf(stderr, "\n"); exit(3);
}
#define RD32(p) (*(uint32_t *)(mem + (uint32_t)(p)))
#define RD16(p) (*(uint16_t *)(mem + (uint32_t)(p)))
#define RD8(p) (mem[(uint32_t)(p)])

/* ModRM: returns true for a register operand */
static int modrm(insn *n, uint32_t *p) {
    uint8_t m = mem[(*p)++]; int mod = m >> 6, rm = m & 7; n->reg = m >> 3 & 7; n->base = n->idx = NZ; n->sh = 0; n->disp = 0;
    if (mod == 3) { n->rm = rm; return 1; }
    if (rm == 4) { uint8_t s = mem[(*p)++]; n->base = s & 7; n->idx = (s >> 3 & 7) == 4 ? NZ : s >> 3 & 7; n->sh = s >> 6; if ((s & 7) == 5 && !mod) { n->base = NZ; mod = 2; } }
    else if (rm == 5 && !mod) mod = 2; else n->base = rm;
    if (mod == 1) n->disp = (int8_t)mem[(*p)++]; else if (mod == 2) { n->disp = RD32(*p); *p += 4; }
    return 0;
}
#define RMF(o) (n->op = reg ? O_##o##_R : O_##o##_M)
static int decode1(insn *n, uint32_t pc) {           /* returns 1 when the block ends */
    static const uint16_t alu[8] = { O_ADD_RR, O_OR_RR, O_ADC_RR, O_SBB_RR, O_AND_RR, O_SUB_RR, O_XOR_RR, O_CMP_RR };
    static const uint16_t alub[8] = { O_ADDB_RR, O_ORB_RR, 0xffff, 0xffff, O_ANDB_RR, O_SUBB_RR, O_XORB_RR, O_CMPB_RR };
    memset(n, 0, sizeof *n); n->pc = pc; n->base = n->idx = NZ; uint32_t p = pc; int o16 = 0, rep = 0, reg, end = 0;
    for (;; p++) { uint8_t b = mem[p]; if (b == 0x66) o16 = 1; else if (b == 0xf2 || b == 0xf3) rep = b; else break; }
    uint8_t b = mem[p++];
    if (o16 && !(b == 0x0f || b == 0x89 || b == 0x8b || b == 0xc7 || b == 0x90 || b == 0x83 || b == 0x81 || b == 0x39 || b == 0x3b || b == 0x3d || (b >= 0xb8 && b <= 0xbf))) die("16-bit form", pc);
    if (b < 0x40 && (b & 7) < 6) {
        int k = b >> 3 & 7, f = b & 7; const uint16_t *t = f & 1 ? alu : alub; if (t[k] == 0xffff) die("byte op", pc);
        if (o16 && k != 7) die("16-bit alu", pc);
        if (f == 5 && o16) { n->rm = 0; n->op = O_CMPW_RI; n->imm = RD16(p); p += 2; }
        else if (f >= 4) { n->rm = 0; n->op = t[k] + 3; if (f == 4) n->imm = mem[p++]; else { n->imm = RD32(p); p += 4; } }
        else { reg = modrm(n, &p); n->op = t[k];
            if (reg) { if (f & 2) { int x = n->reg; n->reg = n->rm; n->rm = x; } }   /* RR: rm op= reg */
            else n->op += f & 2 ? 1 : 2;
            if (o16) n->op = reg ? O_CMPW_RR : f & 2 ? O_CMPW_RM : O_CMPW_MR; }
    } else switch (b) {
    case 0x40 ... 0x47: n->op = O_INC_R; n->rm = b & 7; break;
    case 0x48 ... 0x4f: n->op = O_DEC_R; n->rm = b & 7; break;
    case 0x50 ... 0x57: n->op = O_PUSH_R; n->rm = b & 7; break;
    case 0x58 ... 0x5f: n->op = O_POP_R; n->rm = b & 7; break;
    case 0x68: n->op = O_PUSH_I; n->imm = RD32(p); p += 4; break;
    case 0x6a: n->op = O_PUSH_I; n->imm = (int8_t)mem[p++]; break;
    case 0x69: case 0x6b: reg = modrm(n, &p); if (b == 0x69) { n->imm = RD32(p); p += 4; } else n->imm = (int8_t)mem[p++]; n->op = reg ? O_IMUL_RRI : O_IMUL_RMI; break;
    case 0x70 ... 0x7f: n->op = O_JO + (b & 15); n->imm = (int8_t)mem[p++]; n->imm += p; break;
    case 0x80: reg = modrm(n, &p); n->imm = mem[p++]; if (alub[n->reg] == 0xffff) die("byte op", pc); n->op = alub[n->reg] + (reg ? 3 : 4); break;
    case 0x81: case 0x83: reg = modrm(n, &p);
        if (o16) { if (n->reg != 7) die("16-bit alu", pc); if (b == 0x81) { n->imm = RD16(p); p += 2; } else n->imm = (uint16_t)(int8_t)mem[p++]; n->op = reg ? O_CMPW_RI : O_CMPW_MI; break; }
        if (b == 0x81) { n->imm = RD32(p); p += 4; } else n->imm = (int8_t)mem[p++]; n->op = alu[n->reg] + (reg ? 3 : 4); break;
    case 0x84: reg = modrm(n, &p); n->op = reg ? O_TESTB_RR : O_TESTB_MR; break;
    case 0x85: reg = modrm(n, &p); n->op = reg ? O_TEST_RR : O_TEST_MR; break;
    case 0x88: reg = modrm(n, &p); n->op = reg ? O_MOVB_RR : O_MOVB_MR; break;
    case 0x89: reg = modrm(n, &p); n->op = o16 ? (reg ? O_MOVW_RR : O_MOVW_MR) : reg ? O_MOV_RR : O_MOV_MR; break;
    case 0x8a: reg = modrm(n, &p); if (reg) { int x = n->reg; n->reg = n->rm; n->rm = x; n->op = O_MOVB_RR; } else n->op = O_MOVB_RM; break;
    case 0x8b: reg = modrm(n, &p); if (reg) { int x = n->reg; n->reg = n->rm; n->rm = x; n->op = o16 ? O_MOVW_RR : O_MOV_RR; } else n->op = o16 ? O_MOVW_RM : O_MOV_RM; break;
    case 0x8d: modrm(n, &p); n->op = O_LEA; break;
    case 0x90: n->op = O_NOP; break;
    case 0x98: n->op = O_CWDE; break;
    case 0x99: n->op = O_CDQ; break;
    case 0xa1: n->op = O_MOV_RM; n->base = n->idx = NZ; n->reg = 0; n->disp = RD32(p); p += 4; break;
    case 0xa3: n->op = O_MOV_MR; n->base = n->idx = NZ; n->reg = 0; n->disp = RD32(p); p += 4; break;
    case 0xa4: n->op = O_MOVSBS; n->cc = rep; break;
    case 0xa5: n->op = O_MOVSL; n->cc = rep; break;
    case 0xa8: n->op = O_TESTB_RI; n->imm = mem[p++]; break;
    case 0xa9: n->op = O_TEST_RI; n->imm = RD32(p); p += 4; break;
    case 0xaa: n->op = O_STOSB; n->cc = rep; break;
    case 0xab: n->op = O_STOSL; n->cc = rep; break;
    case 0xb0 ... 0xb7: n->op = O_MOVB_RI; n->rm = b & 7; n->imm = mem[p++]; break;
    case 0xb8 ... 0xbf: if (o16) { n->op = O_MOVW_RI; n->rm = b & 7; n->imm = RD16(p); p += 2; break; } n->op = O_MOV_RI; n->rm = b & 7; n->imm = RD32(p); p += 4; break;
    case 0xc0: case 0xd0: case 0xd2: case 0xd3: case 0xc1: case 0xd1: {
        reg = modrm(n, &p); if (b != 0xc1 && b != 0xd1 && b != 0xd3) die("byte shift", pc);
        int k = n->reg == 4 ? 0 : n->reg == 5 ? 1 : n->reg == 7 ? 2 : -1; if (k < 0) die("rotate", pc);
        if (b == 0xd3) { if (!reg) die("shift memory by cl", pc); n->op = O_SHLC_R + k; } else { n->imm = b == 0xc1 ? mem[p++] & 31 : 1; n->op = (reg ? O_SHL_R : O_SHL_M) + k; } break; }
    case 0xc2: n->op = O_RETN; n->imm = RD16(p); p += 2; end = 1; break;
    case 0xc3: n->op = O_RET; end = 1; break;
    case 0xc6: reg = modrm(n, &p); n->imm = mem[p++]; n->op = reg ? O_MOVB_RI : O_MOVB_MI; break;
    case 0xc7: reg = modrm(n, &p); if (o16) { if (reg) die("movw imm,reg", pc); n->imm = RD16(p); p += 2; n->op = O_MOVW_MI; } else { n->imm = RD32(p); p += 4; n->op = reg ? O_MOV_RI : O_MOV_MI; } break;
    case 0xc9: n->op = O_LEAVE; break;
    case 0xe8: n->op = O_CALL; n->imm = RD32(p); p += 4; n->imm += p; break;
    case 0xe9: n->op = O_JMP; n->imm = RD32(p); p += 4; n->imm += p; end = 1; break;
    case 0xeb: n->op = O_JMP; n->imm = (int8_t)mem[p++]; n->imm += p; end = 1; break;
    case 0xfc: n->op = O_NOP; break;                 /* cld: the direction flag is never set here */
    case 0xf6: reg = modrm(n, &p); if (n->reg > 1) die("f6 form", pc); n->imm = mem[p++]; n->op = reg ? O_TESTB_RI : O_TESTB_MI; break;
    case 0xf7: reg = modrm(n, &p); switch (n->reg) {
        case 0: case 1: n->imm = RD32(p); p += 4; n->op = reg ? O_TEST_RI : O_TEST_MI; break;
        case 2: RMF(NOT); break; case 3: RMF(NEG); break; case 4: RMF(MUL); break; case 5: RMF(IMUL1); break; case 6: RMF(DIV); break; case 7: RMF(IDIV); break; } break;
    case 0xff: reg = modrm(n, &p); switch (n->reg) {
        case 0: RMF(INC); break; case 1: RMF(DEC); break; case 2: RMF(CALL); break; case 4: RMF(JMP); end = 1; break;
        case 6: if (reg) n->op = O_PUSH_R; else n->op = O_PUSH_M; break; default: die("ff form", pc); } break;
    case 0xd9: if (mem[p] >= 0xc0) { uint8_t m = mem[p++]; n->rm = m & 7;
            if (m < 0xc8) n->op = O_FLD_ST; else if (m < 0xd0) n->op = O_FXCH; else if (m == 0xe0) n->op = O_FCHS; else if (m == 0xe1) n->op = O_FABS; else if (m == 0xe8) n->op = O_FLD1; else if (m == 0xee) n->op = O_FLDZ; else die("x87", pc); }
        else { modrm(n, &p); if (n->reg == 0) n->op = O_FLDS; else if (n->reg == 2) n->op = O_FSTS; else if (n->reg == 3) n->op = O_FSTPS; else die("x87", pc); } break;
    case 0xdb: if (mem[p] >= 0xc0) die("x87", pc); modrm(n, &p); if (n->reg == 0) n->op = O_FILDL; else die("x87", pc); break;
    case 0xdd: if (mem[p] >= 0xc0) { uint8_t m = mem[p++]; n->rm = m & 7; if (m >= 0xd8 && m < 0xe0) n->op = O_FSTP_ST; else die("x87", pc); }
        else { modrm(n, &p); if (n->reg == 0) n->op = O_FLDL; else if (n->reg == 2) n->op = O_FSTL; else if (n->reg == 3) n->op = O_FSTPL; else die("x87", pc); } break;
    case 0xdf: if (mem[p] >= 0xc0) die("x87", pc); modrm(n, &p); if (n->reg == 5) n->op = O_FILDLL; else die("x87", pc); break;
    case 0x0f: b = mem[p++]; switch (b) {
        case 0x40 ... 0x4f: reg = modrm(n, &p); RMF(CMOV); n->cc = b & 15; break;
        case 0x80 ... 0x8f: n->op = O_JO + (b & 15); n->imm = RD32(p); p += 4; n->imm += p; break;
        case 0x90 ... 0x9f: reg = modrm(n, &p); RMF(SETCC); n->cc = b & 15; break;
        case 0xaf: reg = modrm(n, &p); n->op = reg ? O_IMUL_RR : O_IMUL_RM; break;
        case 0xb6: reg = modrm(n, &p); RMF(MOVZB); break; case 0xb7: reg = modrm(n, &p); RMF(MOVZW); break;
        case 0xbe: reg = modrm(n, &p); RMF(MOVSB); break; case 0xbf: reg = modrm(n, &p); RMF(MOVSW); break;
        case 0x1f: modrm(n, &p); n->op = O_NOP; break;
        case 0x10: case 0x11: case 0x28: case 0x29: case 0x6f: case 0x7f: { reg = modrm(n, &p); int st = b == 0x11 || b == 0x29 || b == 0x7f;
            if (b >= 0x6f && !o16 && !rep) die("mmx", pc);
            int k = b <= 0x11 && rep == 0xf2 ? O_MOVSD_RR : b <= 0x11 && rep == 0xf3 ? O_MOVSS_RR : O_MOVAPS_RR;
            if (reg && st) { int x = n->reg; n->reg = n->rm; n->rm = x; } n->op = k + (reg ? 0 : st ? 2 : 1); break; }
        case 0x2a: reg = modrm(n, &p); if (rep == 0xf2) RMF(CVTSI2SD); else if (rep == 0xf3) RMF(CVTSI2SS); else die("cvt", pc); break;
        case 0x2c: reg = modrm(n, &p); if (rep == 0xf2) RMF(CVTTSD2SI); else if (rep == 0xf3) RMF(CVTTSS2SI); else die("cvt", pc); break;
        case 0x2e: case 0x2f: reg = modrm(n, &p); if (o16) RMF(ucomsd); else RMF(ucomss); break;
        case 0x51: case 0x58: case 0x59: case 0x5c: case 0x5d: case 0x5e: case 0x5f: { reg = modrm(n, &p); if (!rep) die("packed", pc);
            int k = b == 0x51 ? O_sqrtsd_R : b == 0x58 ? O_addsd_R : b == 0x59 ? O_mulsd_R : b == 0x5c ? O_subsd_R : b == 0x5d ? O_minsd_R : b == 0x5e ? O_divsd_R : O_maxsd_R;
            n->op = k + (rep == 0xf3 ? 2 : 0) + !reg; break; }
        case 0x54: case 0xdb: reg = modrm(n, &p); RMF(PAND); break; case 0x55: case 0xdf: reg = modrm(n, &p); RMF(PANDN); break;
        case 0x56: case 0xeb: reg = modrm(n, &p); RMF(POR); break; case 0x57: case 0xef: reg = modrm(n, &p); RMF(PXOR); break;
        case 0x5a: reg = modrm(n, &p); if (rep == 0xf2) RMF(CVTSD2SS); else if (rep == 0xf3) RMF(CVTSS2SD); else die("packed cvt", pc); break;
        case 0x6e: reg = modrm(n, &p); n->op = reg ? O_MOVD_XR : O_MOVD_XM; break;
        case 0x7e: reg = modrm(n, &p); if (rep == 0xf3) n->op = reg ? O_MOVQ_XX : O_MOVQ_XM; else n->op = reg ? O_MOVD_RX : O_MOVD_MX; break;
        case 0xd6: reg = modrm(n, &p); if (reg) die("movq", pc); n->op = O_MOVQ_MX; break;
        default: die("unknown 0f instruction", pc); } break;
    default: die("unknown instruction", pc);
    }
    n->next = p; n->h = labels[n->op]; return end;
}
static int decode(insn *n, uint32_t pc) {
    if (setjmp(undecoded)) { decoding = 0; memset(n, 0, sizeof *n); n->op = O_BAD; n->base = n->idx = NZ; n->pc = pc; n->h = labels[O_BAD]; return 1; }
    decoding = 1; int end = decode1(n, pc); decoding = 0; return end;
}
static insn *lookup(uint32_t pc) {                   /* the decoded instruction at pc; decodes its block */
    if (pc < lo_ || pc >= hi_) die("jump outside the code", pc);
    if (map[pc - lo_]) return map[pc - lo_];
    insn *first = &code[ncode];
    for (;;) {
        if (ncode + 2 > cap) die("code cache full", pc);
        insn *n = &code[ncode++];
        if (map[pc - lo_]) { memset(n, 0, sizeof *n); n->op = O_GOTO; n->base = n->idx = NZ; n->h = labels[O_GOTO]; n->to = map[pc - lo_]; break; }
        map[pc - lo_] = n;
        if (natives[pc - lo_]) { memset(n, 0, sizeof *n); n->op = O_NATIVE; n->base = n->idx = NZ; n->h = labels[O_NATIVE]; n->pc = pc; break; }
        int end = decode(n, pc); pc = n->next; if (end) break;
    }
    return first;
}

static uint32_t flags(const x86 *c) {
    uint32_t a = c->fa, b = c->fb, r, f = 0;
    switch (c->fk) { case F_RAW: return a; case F_LOG: r = a; break;
    case F_ADD: r = a + b; f = (r < a ? CF : 0) | ((~(a ^ b) & (a ^ r)) >> 31 ? OF : 0); break;
    default: r = a - b; f = (a < b ? CF : 0) | (((a ^ b) & (a ^ r)) >> 31 ? OF : 0); }
    return f | (r ? 0 : ZF) | (r >> 31 ? SF : 0) | (__builtin_parity(r & 255) ? 0 : PF);
}
static int cond_raw(uint32_t f, int cc) { int v; switch (cc >> 1) { case 0: v = f & OF; break; case 1: v = f & CF; break; case 2: v = f & ZF; break; case 3: v = f & (CF | ZF); break;
    case 4: v = f & SF; break; case 5: v = f & PF; break; case 6: v = !(f & SF) != !(f & OF); break; default: v = (f & ZF) || !(f & SF) != !(f & OF); } return !!v ^ (cc & 1); }
static inline int cond(const x86 *c, int cc) {
    if (c->fk == F_SUB) { uint32_t a = c->fa, b = c->fb; switch (cc) { case 2: return a < b; case 3: return a >= b; case 4: return a == b; case 5: return a != b; case 6: return a <= b; case 7: return a > b;
        case 12: return (int32_t)a < (int32_t)b; case 13: return (int32_t)a >= (int32_t)b; case 14: return (int32_t)a <= (int32_t)b; case 15: return (int32_t)a > (int32_t)b; } }
    else if (c->fk == F_LOG) { int32_t r = c->fa; switch (cc) { case 4: return !r; case 5: return r != 0; case 8: return r < 0; case 9: return r >= 0; } }
    return cond_raw(flags(c), cc);
}
static inline int32_t toint(double v) { return v >= -2147483648.0 && v < 2147483648.0 ? (int32_t)v : INT32_MIN; }   /* as cvtt*: out of range is 0x80000000 */
static inline uint8_t *b8(x86 *c, int r) { return (uint8_t *)&c->r[r & 3] + (r >> 2); }

#if defined(__aarch64__) && defined(__APPLE__)
#include "x86j.inc"
#define HOT if (++n->heat == 60) translate(n);
#else
#define HOT ;                                        /* ponytail: all is interpreted on Intel */
#endif
void x86_call(x86 *c, uint32_t addr) {
    static const void *const tab[] = {
#define X(n) &&L_##n,
    OPS(X)
#undef X
    };
    static insn stop; labels = tab;
    if (!c) return;
    if (!stop.h) stop.h = &&L_stop, stop.base = stop.idx = NZ;
    uint32_t *r = c->r; xmm_t *x = c->x; insn *n = lookup(addr); const uint32_t end_esp = r[4];
#ifdef X86_COUNT
#define GO do { c->count++; goto *n->h; } while (0)
#else
#define GO goto *n->h
#endif
#define NEXT do { n++; GO; } while (0)
#define EA (n->disp + r[n->base] + (r[n->idx] << n->sh))
#define M32 (*(uint32_t *)(mem + EA))
#define M16 (*(uint16_t *)(mem + EA))
#define M8 (mem[EA])
#define MD (*(double *)(mem + EA))
#define MF (*(float *)(mem + EA))
#define SUBF(a, b) (c->fk = F_SUB, c->fa = (a), c->fb = (b))
#define ADDF(a, b) (c->fk = F_ADD, c->fa = (a), c->fb = (b))
#define LOGF(v) (c->fk = F_LOG, c->fa = (v))
#define BR(cc) if (cond(c, cc)) { if (!n->to) n->to = lookup(n->imm); n = n->to; HOT GO; } NEXT;
    r[4] -= 4; RD32(r[4]) = 0;                       /* return address 0 ends the run */
    GO;
/* d: lvalue, s: value */
#define A_ADD(d, s) { uint32_t a = d, b = s; d = a + b; ADDF(a, b); }
#define A_SUB(d, s) { uint32_t a = d, b = s; d = a - b; SUBF(a, b); }
#define A_CMP(d, s) { uint32_t a = d, b = s; SUBF(a, b); }
#define A_AND(d, s) { uint32_t v = d & (s); d = v; LOGF(v); }
#define A_OR(d, s) { uint32_t v = d | (s); d = v; LOGF(v); }
#define A_XOR(d, s) { uint32_t v = d ^ (s); d = v; LOGF(v); }
#define A_TEST(d, s) { uint32_t v = d & (s); LOGF(v); }
#define A_MOV(d, s) { d = s; }
#define CARRY(d, s, sub) { uint32_t a = d, b = s, cy = flags(c) & CF; uint64_t w = sub ? (uint64_t)a - b - cy : (uint64_t)a + b + cy; uint32_t v = w; d = v; \
    c->fk = F_RAW; c->fa = (w >> 32 ? CF : 0) | (v ? 0 : ZF) | (v >> 31 ? SF : 0) | (__builtin_parity(v & 255) ? 0 : PF) | (((sub ? (a ^ b) : ~(a ^ b)) & (a ^ v)) >> 31 ? OF : 0); }
#define A_ADC(d, s) CARRY(d, s, 0)
#define A_SBB(d, s) CARRY(d, s, 1)
#define G(o) L_##o##_RR: A_##o(r[n->rm], r[n->reg]) NEXT; L_##o##_RM: A_##o(r[n->reg], M32) NEXT; L_##o##_MR: { uint32_t *m = &M32; A_##o(*m, r[n->reg]) } NEXT; \
    L_##o##_RI: A_##o(r[n->rm], n->imm) NEXT; L_##o##_MI: { uint32_t *m = &M32; A_##o(*m, n->imm) } NEXT;
    G(ADD) G(OR) G(ADC) G(SBB) G(AND) G(SUB) G(XOR) G(CMP) G(TEST) G(MOV)
/* bytes: operands moved to the top so that the 32-bit flag rules hold. ponytail: PF is wrong for these; nothing here reads it after a byte op */
#define B_ADD(d, s) { uint32_t a = (uint32_t)d << 24, b = (uint32_t)(s) << 24; ADDF(a, b); d = (a + b) >> 24; }
#define B_SUB(d, s) { uint32_t a = (uint32_t)d << 24, b = (uint32_t)(s) << 24; SUBF(a, b); d = (a - b) >> 24; }
#define B_CMP(d, s) { SUBF((uint32_t)d << 24, (uint32_t)(s) << 24); }
#define B_AND(d, s) { d &= (s); LOGF((uint32_t)d << 24); }
#define B_OR(d, s) { d |= (s); LOGF((uint32_t)d << 24); }
#define B_XOR(d, s) { d ^= (s); LOGF((uint32_t)d << 24); }
#define B_TEST(d, s) { LOGF((uint32_t)(d & (s)) << 24); }
#define B_MOV(d, s) { d = (s); }
#define GB(o) L_##o##B_RR: B_##o(*b8(c, n->rm), *b8(c, n->reg)) NEXT; L_##o##B_RM: B_##o(*b8(c, n->reg), M8) NEXT; L_##o##B_MR: { uint8_t *m = &M8; B_##o(*m, *b8(c, n->reg)) } NEXT; \
    L_##o##B_RI: B_##o(*b8(c, n->rm), (uint8_t)n->imm) NEXT; L_##o##B_MI: { uint8_t *m = &M8; B_##o(*m, (uint8_t)n->imm) } NEXT;
    GB(ADD) GB(OR) GB(AND) GB(SUB) GB(XOR) GB(CMP) GB(TEST) GB(MOV)
    L_CMPW_MI: SUBF((uint32_t)M16 << 16, n->imm << 16); NEXT;
    L_CMPW_RI: SUBF(r[n->rm] << 16, n->imm << 16); NEXT;
    L_CMPW_MR: SUBF((uint32_t)M16 << 16, r[n->reg] << 16); NEXT;
    L_CMPW_RM: SUBF(r[n->reg] << 16, (uint32_t)M16 << 16); NEXT;
    L_CMPW_RR: SUBF(r[n->rm] << 16, r[n->reg] << 16); NEXT;
    L_MOVW_MR: M16 = r[n->reg]; NEXT; L_MOVW_MI: M16 = n->imm; NEXT; L_MOVW_RI: *(uint16_t *)&r[n->rm] = n->imm; NEXT;
    L_MOVW_RM: *(uint16_t *)&r[n->reg] = M16; NEXT; L_MOVW_RR: *(uint16_t *)&r[n->rm] = r[n->reg]; NEXT;
    L_MOVZB_R: r[n->reg] = *b8(c, n->rm); NEXT; L_MOVZB_M: r[n->reg] = M8; NEXT;
    L_MOVSB_R: r[n->reg] = (int8_t)*b8(c, n->rm); NEXT; L_MOVSB_M: r[n->reg] = (int8_t)M8; NEXT;
    L_MOVZW_R: r[n->reg] = (uint16_t)r[n->rm]; NEXT; L_MOVZW_M: r[n->reg] = M16; NEXT;
    L_MOVSW_R: r[n->reg] = (int16_t)r[n->rm]; NEXT; L_MOVSW_M: r[n->reg] = (int16_t)M16; NEXT;
    L_LEA: r[n->reg] = EA; NEXT;
    L_PUSH_R: { uint32_t v = r[n->rm]; r[4] -= 4; RD32(r[4]) = v; } NEXT;
    L_PUSH_I: r[4] -= 4; RD32(r[4]) = n->imm; NEXT;
    L_PUSH_M: { uint32_t v = M32; r[4] -= 4; RD32(r[4]) = v; } NEXT;
    L_POP_R: { uint32_t v = RD32(r[4]); r[4] += 4; r[n->rm] = v; } NEXT;
#define KEEPCF(v, ovf) { uint32_t cf = flags(c) & CF; uint32_t w = v; c->fk = F_RAW; c->fa = cf | (w ? 0 : ZF) | (w >> 31 ? SF : 0) | (__builtin_parity(w & 255) ? 0 : PF) | (w == ovf ? OF : 0); }
    L_INC_R: KEEPCF(++r[n->rm], 0x80000000u) NEXT; L_DEC_R: KEEPCF(--r[n->rm], 0x7fffffffu) NEXT;
    L_INC_M: { uint32_t *m = &M32; KEEPCF(++*m, 0x80000000u) } NEXT; L_DEC_M: { uint32_t *m = &M32; KEEPCF(--*m, 0x7fffffffu) } NEXT;
/* ponytail: shifts set ZF/SF only; CF/OF after a shift are not modelled (GCC does not branch on them) */
    L_SHL_R: LOGF(r[n->rm] <<= n->imm); NEXT; L_SHR_R: LOGF(r[n->rm] >>= n->imm); NEXT; L_SAR_R: LOGF(r[n->rm] = (int32_t)r[n->rm] >> n->imm); NEXT;
    L_SHL_M: LOGF(M32 <<= n->imm); NEXT; L_SHR_M: LOGF(M32 >>= n->imm); NEXT; L_SAR_M: { uint32_t *m = &M32; LOGF(*m = (int32_t)*m >> n->imm); } NEXT;
    L_SHLC_R: LOGF(r[n->rm] <<= (r[1] & 31)); NEXT; L_SHRC_R: LOGF(r[n->rm] >>= (r[1] & 31)); NEXT; L_SARC_R: LOGF(r[n->rm] = (int32_t)r[n->rm] >> (r[1] & 31)); NEXT;
    L_IMUL_RR: r[n->reg] *= r[n->rm]; NEXT; L_IMUL_RM: r[n->reg] *= M32; NEXT; L_IMUL_RRI: r[n->reg] = r[n->rm] * n->imm; NEXT; L_IMUL_RMI: r[n->reg] = M32 * n->imm; NEXT;
    L_NOT_R: r[n->rm] = ~r[n->rm]; NEXT; L_NOT_M: M32 ^= ~0u; NEXT;
    L_NEG_R: { uint32_t v = r[n->rm]; r[n->rm] = -v; SUBF(0, v); } NEXT; L_NEG_M: { uint32_t *m = &M32, v = *m; *m = -v; SUBF(0, v); } NEXT;
#define MULU(s) { uint64_t v = (uint64_t)r[0] * (s); r[0] = v; r[2] = v >> 32; } NEXT;
#define MULS(s) { int64_t v = (int64_t)(int32_t)r[0] * (int32_t)(s); r[0] = v; r[2] = v >> 32; } NEXT;
#define DIVU(s) { uint32_t d = s; if (!d) die("divide by zero", n->pc); uint64_t v = (uint64_t)r[2] << 32 | r[0]; r[0] = v / d; r[2] = v % d; } NEXT;
#define DIVS(s) { int32_t d = s; if (!d) die("divide by zero", n->pc); int64_t v = (int64_t)((uint64_t)r[2] << 32 | r[0]); r[0] = v / d; r[2] = v % d; } NEXT;
    L_MUL_R: MULU(r[n->rm]) L_MUL_M: MULU(M32) L_IMUL1_R: MULS(r[n->rm]) L_IMUL1_M: MULS(M32) L_DIV_R: DIVU(r[n->rm]) L_DIV_M: DIVU(M32) L_IDIV_R: DIVS(r[n->rm]) L_IDIV_M: DIVS(M32)
    L_CDQ: r[2] = (int32_t)r[0] >> 31; NEXT; L_CWDE: r[0] = (int16_t)r[0]; NEXT;
    L_SETCC_R: *b8(c, n->rm) = cond(c, n->cc); NEXT; L_SETCC_M: M8 = cond(c, n->cc); NEXT;
    L_CMOV_R: if (cond(c, n->cc)) r[n->reg] = r[n->rm]; NEXT; L_CMOV_M: if (cond(c, n->cc)) r[n->reg] = M32; NEXT;
    L_CALL: r[4] -= 4; RD32(r[4]) = n->next; if (!n->to) n->to = lookup(n->imm); n = n->to; HOT GO;
#define CALLTO(t) { uint32_t v = t; r[4] -= 4; RD32(r[4]) = n->next; n = lookup(v); } GO;
    L_CALL_R: CALLTO(r[n->rm]) L_CALL_M: CALLTO(M32)
    L_RET: { uint32_t v = RD32(r[4]); r[4] += 4; n = v ? lookup(v) : &stop; if (v) HOT } GO;
    L_RETN: { uint32_t v = RD32(r[4]); r[4] += 4 + n->imm; n = v ? lookup(v) : &stop; } GO;
    L_NATIVE: natives[n->pc - lo_](c, &RD32(r[4] + 4)); if (c->jump) { uint32_t v = c->jump; c->jump = 0; n = lookup(v); GO; }
        { uint32_t v = RD32(r[4]); r[4] += 4 + c->pop; c->pop = 0; n = v ? lookup(v) : &stop; } GO;
    L_LEAVE: r[4] = r[5]; r[5] = RD32(r[4]); r[4] += 4; NEXT;
    L_JMP: if (!n->to) n->to = lookup(n->imm); L_GOTO: n = n->to; HOT GO;
    L_JMP_R: n = lookup(r[n->rm]); GO; L_JMP_M: n = lookup(M32); GO;
    L_NOP: NEXT;
    L_BAD: { insn t; decode1(&t, n->pc); die("unknown instruction", n->pc); }
#if defined(__aarch64__) && defined(__APPLE__)
    L_JIT: n = arm[n - code](c, mem); GO;            /* runs translated code up to an instruction that it leaves to this loop */
#else
    L_JIT: NEXT;
#endif
#define STR(body) { uint32_t k = n->cc ? r[1] : 1; while (k--) body if (n->cc) r[1] = 0; } NEXT;
    L_STOSL: STR({ RD32(r[7]) = r[0]; r[7] += 4; }) L_STOSB: STR({ RD8(r[7]) = r[0]; r[7]++; })
    L_MOVSL: STR({ RD32(r[7]) = RD32(r[6]); r[6] += 4; r[7] += 4; }) L_MOVSBS: STR({ RD8(r[7]) = RD8(r[6]); r[6]++; r[7]++; })
    L_JO: BR(0) L_JNO: BR(1) L_JB: BR(2) L_JAE: BR(3) L_JE: BR(4) L_JNE: BR(5) L_JBE: BR(6) L_JA: BR(7)
    L_JS: BR(8) L_JNS: BR(9) L_JP: BR(10) L_JNP: BR(11) L_JL: BR(12) L_JGE: BR(13) L_JLE: BR(14) L_JG: BR(15)
    L_MOVSD_RR: x[n->reg].q[0] = x[n->rm].q[0]; NEXT; L_MOVSD_RM: x[n->reg].d[0] = MD; x[n->reg].q[1] = 0; NEXT; L_MOVSD_MR: MD = x[n->reg].d[0]; NEXT;
    L_MOVSS_RR: x[n->reg].u[0] = x[n->rm].u[0]; NEXT; L_MOVSS_RM: x[n->reg].q[1] = 0; x[n->reg].q[0] = M32; NEXT; L_MOVSS_MR: M32 = x[n->reg].u[0]; NEXT;
    L_MOVAPS_RR: x[n->reg] = x[n->rm]; NEXT; L_MOVAPS_RM: memcpy(&x[n->reg], mem + EA, 16); NEXT; L_MOVAPS_MR: memcpy(mem + EA, &x[n->reg], 16); NEXT;
    L_MOVD_XR: x[n->reg].q[1] = 0; x[n->reg].q[0] = r[n->rm]; NEXT; L_MOVD_XM: x[n->reg].q[1] = 0; x[n->reg].q[0] = M32; NEXT;
    L_MOVD_RX: r[n->rm] = x[n->reg].u[0]; NEXT; L_MOVD_MX: M32 = x[n->reg].u[0]; NEXT;
    L_MOVQ_XM: { double v = MD; x[n->reg].d[0] = v; x[n->reg].q[1] = 0; } NEXT; L_MOVQ_XX: x[n->reg].q[0] = x[n->rm].q[0]; x[n->reg].q[1] = 0; NEXT; L_MOVQ_MX: MD = x[n->reg].d[0]; NEXT;
#define SS(o, e) L_##o##sd_R: { double a = x[n->reg].d[0], b = x[n->rm].d[0]; x[n->reg].d[0] = e; } NEXT; L_##o##sd_M: { double a = x[n->reg].d[0], b = MD; (void)a; x[n->reg].d[0] = e; } NEXT; \
    L_##o##ss_R: { float a = x[n->reg].f[0], b = x[n->rm].f[0]; x[n->reg].f[0] = e; } NEXT; L_##o##ss_M: { float a = x[n->reg].f[0], b = MF; (void)a; x[n->reg].f[0] = e; } NEXT;
    SS(add, a + b) SS(sub, a - b) SS(mul, a * b) SS(div, a / b) SS(min, a < b ? a : b) SS(max, a > b ? a : b)
    L_sqrtsd_R: x[n->reg].d[0] = sqrt(x[n->rm].d[0]); NEXT; L_sqrtsd_M: x[n->reg].d[0] = sqrt(MD); NEXT;
    L_sqrtss_R: x[n->reg].f[0] = sqrtf(x[n->rm].f[0]); NEXT; L_sqrtss_M: x[n->reg].f[0] = sqrtf(MF); NEXT;
#define UC(a_, b_) { double a = a_, b = b_; c->fk = F_RAW; c->fa = a > b ? 0 : a < b ? CF : a == b ? ZF : CF | ZF | PF; } NEXT;
    L_ucomsd_R: UC(x[n->reg].d[0], x[n->rm].d[0]) L_ucomsd_M: UC(x[n->reg].d[0], MD) L_ucomss_R: UC(x[n->reg].f[0], x[n->rm].f[0]) L_ucomss_M: UC(x[n->reg].f[0], MF)
#define LG(o, e) L_##o##_R: { xmm_t *a = &x[n->reg], *b = &x[n->rm]; for (int i = 0; i < 2; i++) a->q[i] = e; } NEXT; L_##o##_M: { xmm_t *a = &x[n->reg], v, *b = &v; memcpy(b, mem + EA, 16); for (int i = 0; i < 2; i++) a->q[i] = e; } NEXT;
    LG(PXOR, a->q[i] ^ b->q[i]) LG(PAND, a->q[i] & b->q[i]) LG(PANDN, ~a->q[i] & b->q[i]) LG(POR, a->q[i] | b->q[i])
    L_CVTSD2SS_R: x[n->reg].f[0] = x[n->rm].d[0]; NEXT; L_CVTSD2SS_M: x[n->reg].f[0] = MD; NEXT; L_CVTSS2SD_R: x[n->reg].d[0] = x[n->rm].f[0]; NEXT; L_CVTSS2SD_M: x[n->reg].d[0] = MF; NEXT;
    L_CVTSI2SD_R: x[n->reg].d[0] = (int32_t)r[n->rm]; NEXT; L_CVTSI2SD_M: x[n->reg].d[0] = (int32_t)M32; NEXT; L_CVTSI2SS_R: x[n->reg].f[0] = (int32_t)r[n->rm]; NEXT; L_CVTSI2SS_M: x[n->reg].f[0] = (int32_t)M32; NEXT;
    L_CVTTSD2SI_R: r[n->reg] = toint(x[n->rm].d[0]); NEXT; L_CVTTSD2SI_M: r[n->reg] = toint(MD); NEXT; L_CVTTSS2SI_R: r[n->reg] = toint(x[n->rm].f[0]); NEXT; L_CVTTSS2SI_M: r[n->reg] = toint(MF); NEXT;
#define PUSHST(v) { double w = v; c->st[c->top = (c->top - 1) & 7] = w; } NEXT;
#define POPST (c->top = (c->top + 1) & 7)
    L_FLDL: PUSHST(MD) L_FLDS: PUSHST(MF) L_FLDZ: PUSHST(0) L_FLD1: PUSHST(1) L_FILDL: PUSHST((int32_t)M32) L_FILDLL: PUSHST(*(int64_t *)(mem + EA)) L_FLD_ST: PUSHST(c->st[(c->top + n->rm) & 7])
    L_FSTL: MD = c->st[c->top]; NEXT; L_FSTPL: MD = c->st[c->top]; POPST; NEXT; L_FSTS: MF = c->st[c->top]; NEXT; L_FSTPS: MF = c->st[c->top]; POPST; NEXT;
    L_FSTP_ST: c->st[(c->top + n->rm) & 7] = c->st[c->top]; POPST; NEXT;
    L_FXCH: { double v = c->st[c->top]; c->st[c->top] = c->st[(c->top + n->rm) & 7]; c->st[(c->top + n->rm) & 7] = v; } NEXT;
    L_FCHS: c->st[c->top] = -c->st[c->top]; NEXT; L_FABS: c->st[c->top] = fabs(c->st[c->top]); NEXT;
    L_stop: if (r[4] != end_esp && r[4] != end_esp + 4) die("stack not balanced at return to", addr);
}

#ifdef X86_CHECK
uint32_t x86_length(uint32_t pc) { insn n; decode1(&n, pc); return n.next - pc; }
#endif
