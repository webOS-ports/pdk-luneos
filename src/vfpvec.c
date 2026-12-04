// VFP short-vector emulation: decoder, interpreter and scanner. See vfpvec.h.
//
// Covered: single-precision VMLA, VMLS, VNMLA, VNMLS, VMUL, VNMUL, VADD, VSUB,
// VDIV, VMOV (register and immediate), VABS, VNEG and VSQRT, with the ARMv7
// short-vector rules, and, which LEN does not affect, VLDR/VSTR/VLDM/VSTM of
// either size and VMOV between a core register and a single-precision one. Of
// the integer instructions only the immediate moves (MOV, MVN, MOVW, MOVT, not
// setting flags, not to pc), which compilers mix into these routines to load
// a float constant. Double-precision arithmetic, VCMP, VCVT, the fused VFMA family and any
// conditional instruction are not covered: vfpvec_step() refuses them, and
// vfpvec_region() refuses a routine that contains them.
//
// Built with -ffp-contract=off: VMLA rounds the product and then the sum, and a
// fused multiply-add would round once. And with -fno-math-errno, so that the
// square root is the VSQRT instruction: libm's sqrtf() sets errno for a
// negative operand, and this runs in a signal handler.

#include "vfpvec.h"

#include <math.h>
#include <string.h>

enum kind { K_NONE, K_DP, K_LDST, K_XFER, K_MOVI };

// MOV/MVN/MOVW/MOVT Rd, #imm
struct movi {
    unsigned rd;
    uint32_t value, keep;   // Rd = (Rd & keep) | value
};

// VMOV Sn, Rt / VMOV Rt, Sn
struct xfer {
    int to_core;
    unsigned rt, sn;
};

enum dpop { OP_MLA, OP_MLS, OP_NMLS, OP_NMLA, OP_MUL, OP_NMUL, OP_ADD, OP_SUB, OP_DIV,
            OP_MOVI, OP_MOV, OP_ABS, OP_NEG, OP_SQRT };

struct dp {
    enum dpop op;
    unsigned d, n, m;   // single-precision register numbers
    uint32_t imm;       // OP_MOVI: the expanded constant
};

enum ldst_form { LS_IA, LS_DB, LS_ONE };

struct ldst {
    enum ldst_form form;
    int load, wback, add;
    unsigned rn;
    unsigned first, words;  // first word of s[], number of words
    uint32_t offset;        // LS_ONE: imm8 * 4
};

static int uncond(uint32_t insn)
{
    return (insn >> 28) == 0xE;
}

// VFPExpandImm for single precision.
static uint32_t expand_imm(uint32_t imm8)
{
    uint32_t b6 = (imm8 >> 6) & 1;
    return ((imm8 & 0x80) << 24) | ((b6 ^ 1) << 30) | (b6 ? 0x3E000000u : 0) |
           ((imm8 & 0x3F) << 19);
}

static int decode_dp(uint32_t insn, struct dp *o)
{
    if (!uncond(insn) || (insn & 0x0F000E10) != 0x0E000A00)
        return 0;
    if (insn & 0x100)                       // sz: double precision
        return 0;
    unsigned opc1 = ((insn >> 20) & 3) | ((insn >> 21) & 4);
    unsigned op = (insn >> 6) & 1;
    o->d = (((insn >> 12) & 0xF) << 1) | ((insn >> 22) & 1);
    o->n = (((insn >> 16) & 0xF) << 1) | ((insn >> 7) & 1);
    o->m = ((insn & 0xF) << 1) | ((insn >> 5) & 1);
    o->imm = 0;
    switch (opc1) {
    case 0: o->op = op ? OP_MLS : OP_MLA; return 1;
    case 1: o->op = op ? OP_NMLA : OP_NMLS; return 1;
    case 2: o->op = op ? OP_NMUL : OP_MUL; return 1;
    case 3: o->op = op ? OP_SUB : OP_ADD; return 1;
    case 4:
        if (op)
            return 0;
        o->op = OP_DIV;
        return 1;
    case 7:
        if (!op) {
            if (insn & 0xA0)                // bits 7 and 5 must be 0
                return 0;
            o->op = OP_MOVI;
            o->imm = expand_imm(((insn >> 12) & 0xF0) | (insn & 0xF));
            return 1;
        }
        {
            unsigned opc2 = (insn >> 16) & 0xF;
            unsigned top = (insn >> 7) & 1;  // opc3 is bit 7 : bit 6, bit 6 is 1 here
            if (opc2 == 0)
                o->op = top ? OP_ABS : OP_MOV;
            else if (opc2 == 1)
                o->op = top ? OP_SQRT : OP_NEG;
            else
                return 0;                   // VCMP, VCVT and the rest: not vector ops
        }
        return 1;
    default:
        return 0;                           // fused multiply-add
    }
}

static int decode_ldst(uint32_t insn, struct ldst *o)
{
    if (!uncond(insn) || (insn & 0x0E000E00) != 0x0C000A00)
        return 0;
    unsigned p = (insn >> 24) & 1, u = (insn >> 23) & 1, w = (insn >> 21) & 1;
    unsigned dbit = (insn >> 22) & 1, vd = (insn >> 12) & 0xF, imm8 = insn & 0xFF;
    int dbl = (int)((insn >> 8) & 1);
    o->load = (int)((insn >> 20) & 1);
    o->rn = (insn >> 16) & 0xF;
    o->add = (int)u;
    o->wback = 0;
    o->offset = 0;
    unsigned reg = dbl ? ((dbit << 4) | vd) : ((vd << 1) | dbit);
    o->first = dbl ? reg * 2 : reg;

    if (p == 1 && w == 0) {                 // VLDR / VSTR
        o->form = LS_ONE;
        o->words = dbl ? 2 : 1;
        o->offset = imm8 * 4;
        return 1;
    }
    if (p == u)                             // P=U=0: core register moves; P=U=1: undefined
        return 0;
    o->form = p ? LS_DB : LS_IA;
    o->wback = (int)w;
    if (o->rn == 15)
        return 0;
    if (dbl && (imm8 & 1))                  // FLDMX/FSTMX
        return 0;
    o->words = imm8;                        // a double is two words
    if (o->words == 0 || o->first + o->words > (dbl ? 64u : 32u))
        return 0;
    return 1;
}

static int decode_xfer(uint32_t insn, struct xfer *o)
{
    if (!uncond(insn) || (insn & 0x0FE00F7F) != 0x0E000A10)
        return 0;
    o->to_core = (int)((insn >> 20) & 1);
    o->rt = (insn >> 12) & 0xF;
    o->sn = (((insn >> 16) & 0xF) << 1) | ((insn >> 7) & 1);
    return o->rt != 15;                     // UNPREDICTABLE (sp is fine in ARM state)
}

static int decode_movi(uint32_t insn, struct movi *o)
{
    if (!uncond(insn))
        return 0;
    o->rd = (insn >> 12) & 0xF;
    if (o->rd == 15)
        return 0;
    uint32_t imm16 = ((insn >> 4) & 0xF000) | (insn & 0xFFF);
    if ((insn & 0x0FFF0000) == 0x03A00000 || (insn & 0x0FFF0000) == 0x03E00000) {
        // MOV / MVN immediate, S clear: imm8 rotated right by twice rot
        uint32_t rot = 2 * ((insn >> 8) & 0xF), imm = insn & 0xFF;
        uint32_t v = rot ? (imm >> rot) | (imm << (32 - rot)) : imm;
        o->value = (insn & 0x00400000) ? ~v : v;
        o->keep = 0;
        return 1;
    }
    if ((insn & 0x0FF00000) == 0x03000000) {        // MOVW
        o->value = imm16;
        o->keep = 0;
        return 1;
    }
    if ((insn & 0x0FF00000) == 0x03400000) {        // MOVT
        o->value = imm16 << 16;
        o->keep = 0xFFFF;
        return 1;
    }
    return 0;
}

static enum kind classify(uint32_t insn, struct dp *dp, struct ldst *ls, struct xfer *x)
{
    if (decode_dp(insn, dp))
        return K_DP;
    if (decode_ldst(insn, ls))
        return K_LDST;
    if (decode_xfer(insn, x))
        return K_XFER;
    struct movi mv;
    if (decode_movi(insn, &mv))
        return K_MOVI;
    return K_NONE;
}

int vfpvec_supported(uint32_t insn)
{
    struct dp dp;
    struct ldst ls;
    struct xfer x;
    return classify(insn, &dp, &ls, &x) != K_NONE;
}

int vfpvec_vector_op(uint32_t insn)
{
    struct dp dp;
    return decode_dp(insn, &dp);
}

int vfpvec_is_vmsr_fpscr(uint32_t insn, unsigned *rt)
{
    if ((insn & 0xFFFF0FFF) != 0xEEE10A10)
        return 0;
    unsigned r = (insn >> 12) & 0xF;
    if (r == 15)
        return 0;
    if (rt)
        *rt = r;
    return 1;
}

static float getf(const struct vfpvec_cpu *c, unsigned i)
{
    float f;
    memcpy(&f, &c->s[i], sizeof f);
    return f;
}

static void setf(struct vfpvec_cpu *c, unsigned i, float f)
{
    memcpy(&c->s[i], &f, sizeof f);
}

// Register i of a vector that starts at r, within r's bank of eight.
static unsigned elem(unsigned r, unsigned i, unsigned stride)
{
    return (r & ~7u) | ((r + i * stride) & 7u);
}

static int exec_dp(struct vfpvec_cpu *c, const struct dp *o)
{
    unsigned len = ((c->fpscr >> 16) & 7) + 1;
    unsigned sf = (c->fpscr >> 20) & 3;
    unsigned stride = sf == 0 ? 1 : sf == 3 ? 2 : 0;
    if (stride == 0 || len * stride > 8)
        return 0;                           // UNPREDICTABLE settings
    if (o->d < 8)
        len = 1;                            // destination in bank 0: scalar

    for (unsigned i = 0; i < len; i++) {
        unsigned d = elem(o->d, i, stride);
        unsigned n = elem(o->n, i, stride);
        unsigned m = o->m < 8 ? o->m : elem(o->m, i, stride);
        float fd = getf(c, d), fn = getf(c, n), fm = getf(c, m), prod;
        uint32_t bits;
        switch (o->op) {
        case OP_MLA:  prod = fn * fm; setf(c, d, fd + prod); break;
        case OP_MLS:  prod = fn * fm; setf(c, d, fd + -prod); break;
        case OP_NMLA: prod = fn * fm; setf(c, d, -fd + -prod); break;
        case OP_NMLS: prod = fn * fm; setf(c, d, -fd + prod); break;
        case OP_MUL:  setf(c, d, fn * fm); break;
        case OP_NMUL: prod = fn * fm; setf(c, d, -prod); break;
        case OP_ADD:  setf(c, d, fn + fm); break;
        case OP_SUB:  setf(c, d, fn - fm); break;
        case OP_DIV:  setf(c, d, fn / fm); break;
        case OP_MOVI: c->s[d] = o->imm; break;
        case OP_MOV:  c->s[d] = c->s[m]; break;
        // VABS and VNEG only touch the sign bit, NaNs included.
        case OP_ABS:  bits = c->s[m]; c->s[d] = bits & 0x7FFFFFFFu; break;
        case OP_NEG:  bits = c->s[m]; c->s[d] = bits ^ 0x80000000u; break;
        case OP_SQRT: setf(c, d, __builtin_sqrtf(fm)); break;
        }
    }
    return 1;
}

static void *guest(const struct vfpvec_cpu *c, uint32_t addr)
{
    return (void *)(c->membase + addr);
}

static int exec_ldst(struct vfpvec_cpu *c, const struct ldst *o, uint32_t addr)
{
    uint32_t base;
    if (o->form == LS_ONE) {
        base = o->rn == 15 ? ((addr + 8) & ~3u) : c->r[o->rn];
        base = o->add ? base + o->offset : base - o->offset;
    } else {
        base = c->r[o->rn];
        if (o->form == LS_DB)
            base -= o->words * 4;
    }
    for (unsigned i = 0; i < o->words; i++) {
        void *p = guest(c, base + i * 4);
        if (o->load)
            memcpy(&c->s[o->first + i], p, 4);
        else
            memcpy(p, &c->s[o->first + i], 4);
    }
    if (o->wback)
        c->r[o->rn] = o->form == LS_DB ? base : base + o->words * 4;
    return 1;
}

int vfpvec_step(struct vfpvec_cpu *cpu, uint32_t insn, uint32_t addr)
{
    struct dp dp;
    struct ldst ls;
    struct xfer x;
    switch (classify(insn, &dp, &ls, &x)) {
    case K_DP:   return exec_dp(cpu, &dp);
    case K_LDST: return exec_ldst(cpu, &ls, addr);
    case K_XFER:
        if (x.to_core)
            cpu->r[x.rt] = cpu->s[x.sn];
        else
            cpu->s[x.sn] = cpu->r[x.rt];
        return 1;
    case K_MOVI: {
        struct movi mv;
        decode_movi(insn, &mv);
        cpu->r[mv.rd] = (cpu->r[mv.rd] & mv.keep) | mv.value;
        return 1;
    }
    default:     return 0;
    }
}

// A plain integer data-processing instruction (or multiply, or other harmless
// instruction of that space) that leaves pc alone: unconditional, bits 27:26 = 00,
// destination not pc. Excludes the load/store, branch and coprocessor spaces.
static int plain_integer(uint32_t insn)
{
    if (!uncond(insn) || (insn & 0x0C000000) != 0)
        return 0;
    if (((insn >> 12) & 0xF) == 15)         // writes pc, or BX/BLX (Rd field 1111)
        return 0;
    // Misc. space with bit 4 set and bit 7 clear (BX, BLX, BXJ, CLZ, ...), and
    // the extra load/stores (bit 7 and bit 4 set, bits 6:5 not 00).
    if ((insn & 0x0F900010) == 0x01000010 && !(insn & 0x80))
        return 0;
    if ((insn & 0x0E000090) == 0x00000090 && (insn & 0x60))
        return 0;
    // SWP, LDREX/STREX and the rest of the synchronisation space.
    if ((insn & 0x0F000090) == 0x01000090)
        return 0;
    return 1;
}

int vfpvec_region(const uint32_t *code, size_t n)
{
    if (n == 0 || !vfpvec_is_vmsr_fpscr(code[0], NULL))
        return 0;
    size_t i = 1;
    unsigned vector_ops = 0;
    for (; i < n && vfpvec_supported(code[i]); i++)
        if (vfpvec_vector_op(code[i]))
            vector_ops++;
    if (!vector_ops)
        return 0;
    for (size_t tail = 0; i < n && tail <= VFPVEC_TAIL_MAX; i++, tail++) {
        if (vfpvec_is_vmsr_fpscr(code[i], NULL))
            return 1;
        if (!plain_integer(code[i]))
            return 0;
    }
    return 0;
}
