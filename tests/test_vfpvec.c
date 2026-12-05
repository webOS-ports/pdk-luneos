// Host tests for src/vfpvec.c: the VFP short-vector interpreter and the
// routine scanner. Encodings come from llvm-mc (-triple=armv7a-linux-gnueabi
// -mattr=+vfp3, +vfp4 for vfma); each is listed with its assembly.
//
//   make test

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "../src/vfpvec.h"

static int failures;
#define CHECK(c) do { if (!(c)) { failures++; \
    printf("  CHECK failed at %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

#define N(a) (sizeof(a) / sizeof((a)[0]))

// FPSCR as Gameloft's routines set it: N, DN, LEN=3 (four), IXE.
#define FPSCR_LEN4 0x82030010u

enum {
    VMSR_FPSCR_R3 = 0xeee13a10,     // vmsr fpscr, r3
    VMRS_R3_FPSCR = 0xeef13a10,     // vmrs r3, fpscr
    BIC_R3_LEN    = 0xe3c33837,     // bic r3, r3, #0x370000
    VADD_S8       = 0xee384a0c,     // vadd.f32 s8, s16, s24
    VADD_S0       = 0xee380a0c,     // vadd.f32 s0, s16, s24
    VADD_S14      = 0xee387a0c,     // vadd.f32 s14, s16, s24
    VADD_S8_M0    = 0xee384a00,     // vadd.f32 s8, s16, s0
    VMLS          = 0xee084a4c,     // vmls.f32 s8, s16, s24
    VNMLA         = 0xee184a4c,     // vnmla.f32 s8, s16, s24
    VNMLS         = 0xee184a0c,     // vnmls.f32 s8, s16, s24
    VNMUL         = 0xee284a4c,     // vnmul.f32 s8, s16, s24
    VSUB          = 0xee384a4c,     // vsub.f32 s8, s16, s24
    VDIV          = 0xee884a0c,     // vdiv.f32 s8, s16, s24
    VMOV_REG      = 0xeeb04a48,     // vmov.f32 s8, s16
    VABS          = 0xeeb04ac8,     // vabs.f32 s8, s16
    VNEG          = 0xeeb14a48,     // vneg.f32 s8, s16
    VSQRT         = 0xeeb14ac8,     // vsqrt.f32 s8, s16
    VMOV_1        = 0xeeb74a00,     // vmov.f32 s8, #1.0
    VMOV_M2_5     = 0xeeb84a04,     // vmov.f32 s8, #-2.5
    VMOV_S9_0125  = 0xeef44a00,     // vmov.f32 s9, #0.125
    VLDMDB_R2     = 0xed322a02,     // vldmdb r2!, {s4, s5}
    VLDR_PC       = 0xeddf1a02,     // vldr s3, [pc, #8]
    VSTR_NEG      = 0xed421a01,     // vstr s3, [r2, #-4]
    VLDR_D17      = 0xedd21b02,     // vldr d17, [r2, #8]
    VPUSH_D8_D9   = 0xed2d8b04,     // vpush {d8, d9}
    VPOP_D8_D9    = 0xecbd8b04,     // vpop {d8, d9}
    VFMA          = 0xeea84a0c,     // vfma.f32 s8, s16, s24
    VCMP          = 0xeeb44a48,     // vcmp.f32 s8, s16
    VCVT          = 0xeebd4ac8,     // vcvt.s32.f32 s8, s16
    VADD_F64      = 0xee384b0c,     // vadd.f64 d4, d8, d12
    VADDEQ        = 0x0e384a0c,     // vaddeq.f32 s8, s16, s24
    VMOV_R0_S8    = 0xee140a10,     // vmov r0, s8
    B_SELF        = 0xeafffffe,     // b .
    BX_LR         = 0xe12fff1e,     // bx lr
    MOV_R3_0      = 0xe3a03000,     // mov r3, #0
    LDR_R3        = 0xe5903000,     // ldr r3, [r0]
    ADD_PC        = 0xe08ff000,     // add pc, pc, r0
    SWP           = 0xe1031092,     // swp r1, r2, [r3]
    LDRH          = 0xe1d210b0,     // ldrh r1, [r2]
    MUL           = 0xe0010392,     // mul r1, r2, r3
    VLDMIAEQ      = 0x0c918a10,     // vldmiaeq r1, {s16-s31}
    VMOV_R0_R1_D8 = 0xec510b18,     // vmov r0, r1, d8 (P=U=0 in the load/store space)
    VDIV_OP1      = 0xee884a4c,     // vdiv.f32 s8, s16, s24 with bit 6 set: undefined
    LDRH_POST     = 0xe0d210b2,     // ldrh r1, [r2], #2
    MOVEQ_R3_0    = 0x03a03000,     // moveq r3, #0
    BKPT          = 0xe1200070,     // bkpt #0
    VMOV_S0_R1    = 0xee001a10,     // vmov s0, r1
    VMOV_S31_R12  = 0xee0fca90,     // vmov s31, r12
    VMOV_R2_S17   = 0xee182a90,     // vmov r2, s17
    VMOVEQ_S0_R1  = 0x0e001a10,     // vmoveq s0, r1
    VMOV_S0_PC    = 0xee00fa10,     // vmov s0, pc: UNPREDICTABLE
    MOV_R2_ONE    = 0xe3a025fe,     // mov r2, #0x3f800000 (1.0f)
    MVN_R1_0      = 0xe3e01000,     // mvn r1, #0
    MOVW_R4       = 0xe3014234,     // movw r4, #0x1234
    MOVT_R4       = 0xe34a4bcd,     // movt r4, #0xabcd
    MOVS_R2_1     = 0xe3b02001,     // movs r2, #1 (sets flags)
    MOV_PC_0      = 0xe3a0f000,     // mov pc, #0
    MOVEQ_R2_1    = 0x03a02001,     // moveq r2, #1
    MOV_R2_R3     = 0xe1a02003,     // mov r2, r3
};

// The vfpmath 4x4 multiply, A = B * A, column-major: r0 = A, r1 = B.
static const uint32_t matmul[] = {
    VMSR_FPSCR_R3,
    0xec918a10,     // vldmia r1, {s16-s31}
    0xec900a08,     // vldmia r0, {s0-s7}
    0xee284a00,     // vmul.f32 s8, s16, s0
    0xee0a4a20,     // vmla.f32 s8, s20, s1
    0xee0c4a01,     // vmla.f32 s8, s24, s2
    0xee0e4a21,     // vmla.f32 s8, s28, s3
    0xee286a02,     // vmul.f32 s12, s16, s4
    0xee0a6a22,     // vmla.f32 s12, s20, s5
    0xee0c6a03,     // vmla.f32 s12, s24, s6
    0xee0e6a23,     // vmla.f32 s12, s28, s7
    0xeca04a08,     // vstmia r0!, {s8-s15}
    0xec900a08,     // vldmia r0, {s0-s7}
    0xee284a00,     // vmul.f32 s8, s16, s0
    0xee0a4a20,     // vmla.f32 s8, s20, s1
    0xee0c4a01,     // vmla.f32 s8, s24, s2
    0xee0e4a21,     // vmla.f32 s8, s28, s3
    0xee286a02,     // vmul.f32 s12, s16, s4
    0xee0a6a22,     // vmla.f32 s12, s20, s5
    0xee0c6a03,     // vmla.f32 s12, s24, s6
    0xee0e6a23,     // vmla.f32 s12, s28, s7
    0xec804a08,     // vstmia r0, {s8-s15}
    BIC_R3_LEN,
    VMSR_FPSCR_R3,
};

// Guest memory: guest address GUEST + i is mem[i].
#define GUEST 0x10000u
static unsigned char mem[4096];

// The i-th float of guest memory.
static float memf(size_t i)
{
    float f;
    memcpy(&f, mem + 4 * i, 4);
    return f;
}

static void cpu_init(struct vfpvec_cpu *c, uint32_t fpscr)
{
    memset(c, 0, sizeof *c);
    c->fpscr = fpscr;
    c->membase = (uintptr_t)mem - GUEST;
}

static float sf(const struct vfpvec_cpu *c, unsigned i)
{
    float f;
    memcpy(&f, &c->s[i], 4);
    return f;
}

static void setsf(struct vfpvec_cpu *c, unsigned i, float f)
{
    memcpy(&c->s[i], &f, 4);
}

static uint32_t bits(float f)
{
    uint32_t u;
    memcpy(&u, &f, 4);
    return u;
}

// Runs code[1..] as the SIGILL handler does; returns the index it stopped at.
static size_t run(struct vfpvec_cpu *c, const uint32_t *code, size_t n, uint32_t at)
{
    size_t i = 1;
    while (i < n && vfpvec_step(c, code[i], at + 4 * (uint32_t)i))
        i++;
    return i;
}

static void test_matmul(void)
{
    float a[16], b[16], want[16];
    for (int i = 0; i < 16; i++) {
        a[i] = (float)(i + 1) * 0.37f - 2.0f;
        b[i] = (float)((i * 7) % 16) * 0.61f + 0.25f;
    }
    // reference, in the routine's own order of operations
    for (int j = 0; j < 4; j++)
        for (int i = 0; i < 4; i++) {
            float acc = b[0 * 4 + i] * a[j * 4 + 0];
            acc = acc + b[1 * 4 + i] * a[j * 4 + 1];
            acc = acc + b[2 * 4 + i] * a[j * 4 + 2];
            acc = acc + b[3 * 4 + i] * a[j * 4 + 3];
            want[j * 4 + i] = acc;
        }
    memcpy(mem, a, sizeof a);
    memcpy(mem + 256, b, sizeof b);

    struct vfpvec_cpu c;
    cpu_init(&c, FPSCR_LEN4);
    c.r[0] = GUEST;
    c.r[1] = GUEST + 256;
    size_t stop = run(&c, matmul, N(matmul), 0x8000);
    CHECK(stop == N(matmul) - 2);                       // at the bic
    CHECK(c.r[0] == GUEST + 32);                        // vstmia r0! wrote back
    CHECK(c.r[1] == GUEST + 256);
    CHECK(memcmp(mem, want, sizeof want) == 0);
    if (memcmp(mem, want, sizeof want) != 0)
        for (int i = 0; i < 16; i++)
            printf("    a[%d] = %g, want %g\n", i, memf((size_t)i), want[i]);

    // With LEN 0 the same code is scalar: only s8 and s12 of each half change.
    memcpy(mem, a, sizeof a);
    cpu_init(&c, 0);
    c.r[0] = GUEST;
    c.r[1] = GUEST + 256;
    run(&c, matmul, N(matmul), 0x8000);
    CHECK(memf(0) == want[0]);
    CHECK(memf(1) == 0.0f);                   // s9 was never written
}

// Fills s16-s31 with 1..16 and s0-s15 with 100 + i.
static void fill(struct vfpvec_cpu *c)
{
    for (unsigned i = 0; i < 16; i++)
        setsf(c, i, 100.0f + (float)i);
    for (unsigned i = 16; i < 32; i++)
        setsf(c, i, (float)(i - 15));
}

static void test_vector_rules(void)
{
    struct vfpvec_cpu c;

    // vector length 4, stride 1: s8..s11 = s16..s19 + s24..s27
    cpu_init(&c, FPSCR_LEN4);
    fill(&c);
    CHECK(vfpvec_step(&c, VADD_S8, 0));
    for (unsigned i = 0; i < 4; i++)
        CHECK(sf(&c, 8 + i) == (float)(1 + i) + (float)(9 + i));
    CHECK(sf(&c, 12) == 112.0f);                        // untouched

    // destination in bank 0: scalar, whatever LEN says
    cpu_init(&c, FPSCR_LEN4);
    fill(&c);
    CHECK(vfpvec_step(&c, VADD_S0, 0));
    CHECK(sf(&c, 0) == 1.0f + 9.0f);
    CHECK(sf(&c, 1) == 101.0f);

    // second operand in bank 0: the same scalar for every element
    cpu_init(&c, FPSCR_LEN4);
    fill(&c);
    CHECK(vfpvec_step(&c, VADD_S8_M0, 0));
    for (unsigned i = 0; i < 4; i++)
        CHECK(sf(&c, 8 + i) == (float)(1 + i) + 100.0f);

    // wrapping inside the bank: s14, s15, s8, s9 = s16.. + s24..
    cpu_init(&c, FPSCR_LEN4);
    fill(&c);
    CHECK(vfpvec_step(&c, VADD_S14, 0));
    CHECK(sf(&c, 14) == 1.0f + 9.0f);
    CHECK(sf(&c, 15) == 2.0f + 10.0f);
    CHECK(sf(&c, 8) == 3.0f + 11.0f);
    CHECK(sf(&c, 9) == 4.0f + 12.0f);
    CHECK(sf(&c, 10) == 110.0f);

    // stride 2 (STRIDE=3), length 2: s8, s10 = s16, s18 + s24, s26
    cpu_init(&c, 0x00310000u);
    fill(&c);
    CHECK(vfpvec_step(&c, VADD_S8, 0));
    CHECK(sf(&c, 8) == 1.0f + 9.0f);
    CHECK(sf(&c, 9) == 109.0f);
    CHECK(sf(&c, 10) == 3.0f + 11.0f);
    CHECK(sf(&c, 11) == 111.0f);

    // stride 2 over a whole bank is UNPREDICTABLE: refused, nothing changed
    cpu_init(&c, 0x00340000u);
    fill(&c);
    struct vfpvec_cpu before = c;
    CHECK(!vfpvec_step(&c, VADD_S8, 0));
    CHECK(memcmp(&c, &before, sizeof c) == 0);
    // so is STRIDE=1 or 2
    cpu_init(&c, 0x00110000u);
    CHECK(!vfpvec_step(&c, VADD_S8, 0));
}

static void test_ops(void)
{
    struct vfpvec_cpu c;
    struct { uint32_t insn; float want; } ops[] = {
        // s8 starts at 108, s16 at 1, s24 at 9; LEN 1 (scalar)
        { VMLS,  108.0f - 1.0f * 9.0f },
        { VNMLA, -108.0f - 1.0f * 9.0f },
        { VNMLS, -108.0f + 1.0f * 9.0f },
        { VNMUL, -(1.0f * 9.0f) },
        { VSUB,  1.0f - 9.0f },
        { VDIV,  1.0f / 9.0f },
        { VMOV_REG, 1.0f },
        { VNEG, -1.0f },
        { VSQRT, 1.0f },
        { VMOV_1, 1.0f },
        { VMOV_M2_5, -2.5f },
    };
    for (size_t i = 0; i < N(ops); i++) {
        cpu_init(&c, 0);
        fill(&c);
        CHECK(vfpvec_step(&c, ops[i].insn, 0));
        if (sf(&c, 8) != ops[i].want) {
            failures++;
            printf("  op %#x: s8 = %g, want %g\n", ops[i].insn, sf(&c, 8), ops[i].want);
        }
    }

    cpu_init(&c, 0);
    setsf(&c, 16, 6.25f);
    CHECK(vfpvec_step(&c, VSQRT, 0));
    CHECK(sf(&c, 8) == 2.5f);
    setsf(&c, 16, -3.0f);
    CHECK(vfpvec_step(&c, VABS, 0));
    CHECK(sf(&c, 8) == 3.0f);
    // VABS/VNEG change only the sign bit, also of a NaN
    c.s[16] = 0xFFC01234u;
    CHECK(vfpvec_step(&c, VABS, 0));
    CHECK(c.s[8] == 0x7FC01234u);
    CHECK(vfpvec_step(&c, VNEG, 0));
    CHECK(c.s[8] == 0x7FC01234u);
    CHECK(vfpvec_step(&c, VMOV_S9_0125, 0));
    CHECK(c.s[9] == bits(0.125f));

    // vector VMOV immediate fills four registers
    cpu_init(&c, FPSCR_LEN4);
    CHECK(vfpvec_step(&c, VMOV_M2_5, 0));
    for (unsigned i = 8; i < 12; i++)
        CHECK(sf(&c, i) == -2.5f);
    CHECK(c.s[12] == 0);
}

static void test_ldst(void)
{
    struct vfpvec_cpu c;
    uint32_t w[8] = { 11, 22, 33, 44, 55, 66, 77, 88 };
    memset(mem, 0, sizeof mem);
    memcpy(mem + 64, w, sizeof w);

    // vldmdb r2!, {s4, s5}: from r2 - 8, r2 written back
    cpu_init(&c, FPSCR_LEN4);
    c.r[2] = GUEST + 64 + 16;
    CHECK(vfpvec_step(&c, VLDMDB_R2, 0));
    CHECK(c.s[4] == 33 && c.s[5] == 44);
    CHECK(c.r[2] == GUEST + 64 + 8);

    // vldr s3, [pc, #8]: Align(pc + 8, 4) + 8 for an instruction at GUEST + 64 - 16
    cpu_init(&c, 0);
    CHECK(vfpvec_step(&c, VLDR_PC, GUEST + 64 - 16));
    CHECK(c.s[3] == 11);

    // vstr s3, [r2, #-4]
    c.r[2] = GUEST + 128;
    CHECK(vfpvec_step(&c, VSTR_NEG, 0));
    CHECK(memcmp(mem + 124, &c.s[3], 4) == 0);
    CHECK(c.r[2] == GUEST + 128);

    // vldr d17, [r2, #8]: words 34 and 35
    c.r[2] = GUEST + 64;
    CHECK(vfpvec_step(&c, VLDR_D17, 0));
    CHECK(c.s[34] == 33 && c.s[35] == 44);

    // vpush {d8, d9} then vpop: sp moves 16 down and back, values round-trip
    cpu_init(&c, 0);
    c.r[13] = GUEST + 1024;
    for (unsigned i = 16; i < 20; i++)
        c.s[i] = 1000 + i;
    CHECK(vfpvec_step(&c, VPUSH_D8_D9, 0));
    CHECK(c.r[13] == GUEST + 1024 - 16);
    uint32_t pushed[4];
    memcpy(pushed, mem + 1024 - 16, 16);
    CHECK(pushed[0] == 1016 && pushed[3] == 1019);
    memset(&c.s[16], 0, 16);
    CHECK(vfpvec_step(&c, VPOP_D8_D9, 0));
    CHECK(c.r[13] == GUEST + 1024);
    CHECK(c.s[16] == 1016 && c.s[19] == 1019);
}

static void test_transfers(void)
{
    struct vfpvec_cpu c;
    cpu_init(&c, FPSCR_LEN4);
    c.r[1] = 0x3fc00000u;
    c.r[12] = 0xdeadbeefu;
    c.s[17] = 0x12345678u;
    CHECK(vfpvec_step(&c, VMOV_S0_R1, 0));
    CHECK(c.s[0] == 0x3fc00000u && c.s[1] == 0);        // one register, LEN or not
    CHECK(vfpvec_step(&c, VMOV_S31_R12, 0));
    CHECK(c.s[31] == 0xdeadbeefu);
    CHECK(vfpvec_step(&c, VMOV_R0_S8, 0));
    CHECK(c.r[0] == c.s[8]);
    CHECK(vfpvec_step(&c, VMOV_R2_S17, 0));
    CHECK(c.r[2] == 0x12345678u);
    CHECK(!vfpvec_vector_op(VMOV_S0_R1));

    // Brothers in Arms 2's C3DMatrix44::Mul_(float): scale by a core register
    const uint32_t scale[] = { VMSR_FPSCR_R3,
        0xec928a10,     // vldmia r2, {s16-s31}
        VMOV_S0_R1,
        0xee288a00,     // vmul.f32 s16, s16, s0
        0xee2aaa00,     // vmul.f32 s20, s20, s0
        0xee2cca00,     // vmul.f32 s24, s24, s0
        0xee2eea00,     // vmul.f32 s28, s28, s0
        0xec828a10,     // vstmia r2, {s16-s31}
        BIC_R3_LEN, VMSR_FPSCR_R3 };
    CHECK(vfpvec_region(scale, N(scale)));
    float m[16];
    for (int i = 0; i < 16; i++)
        m[i] = (float)i - 3.5f;
    memcpy(mem, m, sizeof m);
    cpu_init(&c, FPSCR_LEN4);
    c.r[2] = GUEST;
    c.r[1] = bits(2.5f);
    CHECK(run(&c, scale, N(scale), 0) == N(scale) - 2);
    for (int i = 0; i < 16; i++)
        CHECK(memf((size_t)i) == m[i] * 2.5f);
}

static void test_immediates(void)
{
    struct vfpvec_cpu c;
    cpu_init(&c, FPSCR_LEN4);
    c.r[1] = 7;
    c.r[4] = 0xffffffffu;
    CHECK(vfpvec_step(&c, MOV_R2_ONE, 0) && c.r[2] == 0x3f800000u);
    CHECK(vfpvec_step(&c, MVN_R1_0, 0) && c.r[1] == 0xffffffffu);
    CHECK(vfpvec_step(&c, MOVW_R4, 0) && c.r[4] == 0x1234u);    // clears the top half
    CHECK(vfpvec_step(&c, MOVT_R4, 0) && c.r[4] == 0xabcd1234u); // keeps the bottom half
    CHECK(vfpvec_step(&c, MOV_R3_0, 0) && c.r[3] == 0);
    CHECK(!vfpvec_vector_op(MOV_R2_ONE));

    // Brothers in Arms 2's multiply that sets w = 1.0: the mov sits between
    // vector instructions, so it has to run in the handler too
    const uint32_t w1[] = { VMSR_FPSCR_R3, VMOV_S0_R1, VADD_S8, MOV_R2_ONE,
                            0xee052a90,     // vmov s11, r2
                            VADD_S8, BIC_R3_LEN, VMSR_FPSCR_R3 };
    CHECK(vfpvec_region(w1, N(w1)));
    cpu_init(&c, FPSCR_LEN4);
    CHECK(run(&c, w1, N(w1), 0) == N(w1) - 2);
    CHECK(c.r[2] == 0x3f800000u);
}

static void test_refused(void)
{
    const uint32_t no[] = { VFMA, VCMP, VCVT, VADD_F64, VADDEQ, VMSR_FPSCR_R3,
                            VMRS_R3_FPSCR, B_SELF, BX_LR, LDR_R3, MUL, VLDMIAEQ,
                            VMOV_R0_R1_D8, VDIV_OP1, VMOVEQ_S0_R1, VMOV_S0_PC, MOVS_R2_1,
                            MOV_PC_0, MOVEQ_R2_1, MOV_R2_R3 };
    for (size_t i = 0; i < N(no); i++) {
        struct vfpvec_cpu c, before;
        cpu_init(&c, FPSCR_LEN4);
        fill(&c);
        before = c;
        if (vfpvec_step(&c, no[i], 0) || vfpvec_supported(no[i])) {
            failures++;
            printf("  %#x was executed\n", no[i]);
        }
        CHECK(memcmp(&c, &before, sizeof c) == 0);
    }
    CHECK(vfpvec_vector_op(VADD_S8));
    CHECK(!vfpvec_vector_op(VPUSH_D8_D9));

    unsigned rt = 99;
    CHECK(vfpvec_is_vmsr_fpscr(VMSR_FPSCR_R3, &rt) && rt == 3);
    CHECK(!vfpvec_is_vmsr_fpscr(VMRS_R3_FPSCR, NULL));
    CHECK(!vfpvec_is_vmsr_fpscr(0x0ee13a10, NULL));     // vmsreq
    CHECK(!vfpvec_is_vmsr_fpscr(0xeee1fa10, NULL));     // rt = pc
}

static void test_region(void)
{
    CHECK(vfpvec_region(matmul, N(matmul)));
    // cut short before the closing vmsr
    CHECK(!vfpvec_region(matmul, N(matmul) - 1));
    // not starting at a vmsr
    CHECK(!vfpvec_region(matmul + 1, N(matmul) - 1));

    uint32_t code[32];
    // no vector op at all
    const uint32_t loads_only[] = { VMSR_FPSCR_R3, VPUSH_D8_D9, VPOP_D8_D9, BIC_R3_LEN, VMSR_FPSCR_R3 };
    CHECK(!vfpvec_region(loads_only, N(loads_only)));
    // plain integer work between the last vector op and the vmsr is fine
    const uint32_t tail_ok[] = { VMSR_FPSCR_R3, VADD_S8, MUL, MOV_R3_0, BIC_R3_LEN, VMSR_FPSCR_R3 };
    CHECK(vfpvec_region(tail_ok, N(tail_ok)));
    // ... but no branch, pc write, breakpoint, memory access, condition or VFP
    // instruction there
    const uint32_t bad_tail[] = { B_SELF, BX_LR, ADD_PC, LDR_R3, SWP, LDRH, LDRH_POST, MOVEQ_R3_0,
                                  BKPT, VMOV_R0_S8, VADD_S8, VFMA };
    for (size_t i = 0; i < N(bad_tail); i++) {
        memcpy(code, tail_ok, sizeof tail_ok);
        code[3] = bad_tail[i];            // after the first integer instruction
        if (vfpvec_region(code, N(tail_ok))) {
            failures++;
            printf("  region with %#x in its tail accepted\n", bad_tail[i]);
        }
    }
    // a refused VFP instruction inside the vector part ends it early: the
    // vector add after it would then run natively, as a scalar
    const uint32_t gap[] = { VMSR_FPSCR_R3, VADD_S8, VCMP, VADD_S8, BIC_R3_LEN, VMSR_FPSCR_R3 };
    CHECK(!vfpvec_region(gap, N(gap)));
    // the closing vmsr must come within VFPVEC_TAIL_MAX integer instructions
    code[0] = VMSR_FPSCR_R3;
    code[1] = VADD_S8;
    for (size_t i = 2; i < 2 + VFPVEC_TAIL_MAX; i++)
        code[i] = MUL;
    code[2 + VFPVEC_TAIL_MAX] = VMSR_FPSCR_R3;
    CHECK(vfpvec_region(code, 3 + VFPVEC_TAIL_MAX));
    code[2 + VFPVEC_TAIL_MAX] = MUL;
    code[3 + VFPVEC_TAIL_MAX] = VMSR_FPSCR_R3;
    CHECK(!vfpvec_region(code, 4 + VFPVEC_TAIL_MAX));
    CHECK(!vfpvec_region(code, 0));
}

int main(void)
{
    test_matmul();
    test_vector_rules();
    test_ops();
    test_ldst();
    test_refused();
    test_transfers();
    test_immediates();
    test_region();
    printf("test_vfpvec: %s (%d failures)\n", failures ? "FAIL" : "ok", failures);
    return failures != 0;
}
